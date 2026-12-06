#include "bridge_client.h"
#include "devlog.h"
#include "duplex_audio.h"

#include <ArduinoJson.h>
#include <esp_websocket_client.h>
#include <esp_err.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <time.h>
#include <cstring>
#include <atomic>

#include "bridge_config.h"

namespace {
constexpr size_t kFrameSamples = 640;  // 40 ms @ 16 kHz mono
constexpr size_t kFrameBytes = kFrameSamples * sizeof(int16_t);
constexpr size_t kHeaderBytes = 21;
// Four 40 ms frames keep upload writes bounded while leaving enough headroom
// for the always-on I2S/AEC path and the TLS task on the ESP32-S3.
constexpr size_t kMaxBatchFrames = 4;
constexpr size_t kTxQueueSlots = 32;  // 1.28 s back-pressure budget
constexpr size_t kRxQueueSlots = 32;  // 1.28 s playback jitter budget
constexpr uint32_t kSocketAttemptTimeoutMs = 20000;
constexpr uint32_t kSocketRetryDelayMs = 5000;

esp_websocket_client_handle_t socket_client = nullptr;
Preferences preferences;
portMUX_TYPE queue_mux = portMUX_INITIALIZER_UNLOCKED;
// Large buffers live in PSRAM (allocated once in ensure_buffers()) so they do
// not eat the scarce internal SRAM needed by WiFi/TLS/I2S DMA. They are only
// touched by tasks (never ISRs) and never handed to DMA.
using Frame = int16_t[kFrameSamples];
Frame* tx_queue = nullptr;
Frame* rx_queue = nullptr;
size_t tx_head = 0, tx_tail = 0, tx_count = 0;
size_t rx_head = 0, rx_tail = 0, rx_count = 0;
size_t rx_queue_high_water = 0;
int16_t tx_partial[kFrameSamples];
size_t tx_partial_count = 0;
constexpr size_t kPacketBytes = kHeaderBytes + kFrameBytes * kMaxBatchFrames;
uint8_t* packet = nullptr;
uint8_t turn_bytes[16]{};
uint8_t playback_turn_bytes[16]{};
char playback_turn_id[37] = "";
bool playback_id_valid = false;
char turn_id[37]{};
char session_id[64] = "";
char current_mode[12] = "companion";
constexpr const char* kChatModels[] = {"companion", "feiyu", "hermes", "codex"};
constexpr size_t kChatModelCount = sizeof(kChatModels) / sizeof(kChatModels[0]);
// Keep physical-button cycling in the same order as the on-screen brain
// selector (companion, Hermes, Feiyu, Codex). The index table above is used
// for name lookup and must not define the user-facing cycle order.
constexpr const char* kChatCycleModels[] = {"companion", "hermes", "feiyu", "codex"};
bool chat_available[kChatModelCount] = {};
size_t selected_chat = 0;
char pending_mode[12] = "";
char queued_mode[12] = "";
uint32_t pending_mode_since_ms = 0;
uint32_t pending_mode_event_id = 0;
constexpr uint32_t kModeAckTimeoutMs = 5000;
portMUX_TYPE diagnostic_mux = portMUX_INITIALIZER_UNLOCKED;
char pending_diagnostic_id[37] = "";
bool diagnostic_request_pending = false;

size_t chatModelIndex(const char* name) {
  for (size_t i = 0; i < kChatModelCount; ++i) {
    if (strcmp(name, kChatModels[i]) == 0) return i;
  }
  return kChatModelCount;
}
char text_line[112] = "";
uint32_t event_sequence = 0;
uint32_t tx_sequence = 0;
uint32_t rx_sequence = 0;
std::atomic<bool> socket_connected{false};
std::atomic<bool> hello_pending{false};
std::atomic<bool> disconnect_pending{false};
std::atomic<uint32_t> socket_disconnected_at_ms{0};
bool session_ready = false;
std::atomic<bool> turn_active{false};
std::atomic<bool> tts_active{false};
std::atomic<bool> turn_ending{false};
std::atomic<bool> continuous_listen{false};
std::atomic<bool> continuous_ready{false};
uint32_t reconnect_count = 0;
uint32_t last_heartbeat_ms = 0;
uint32_t last_tx_report_ms = 0;
uint32_t last_devlog_flush_ms = 0;
std::atomic<uint32_t> rx_audio_frames{0};
uint32_t capture_hold_ms = 0;
uint32_t mic_record_requests = 0;
uint32_t mic_callback_blocks = 0;
uint32_t mic_captured_samples = 0;
uint32_t mic_callback_span_ms = 0;
uint32_t tx_send_calls = 0;
uint32_t tx_send_total_ms = 0;
uint32_t tx_send_max_ms = 0;
uint32_t tx_queue_high_water = 0;
uint32_t tx_overflow_events = 0;
std::atomic<uint32_t> rx_drop_events{0};
std::atomic<uint32_t> rx_protocol_errors{0};
std::atomic<bool> tx_overflow{false};
std::atomic<bool> rx_protocol_error{false};
char status_line[48] = "语音未连接";
std::atomic<uint32_t> error_notice_until_ms{0};
char wifi_ssid[64] = "";
char wifi_password[96] = "";
char device_token[160] = "";
char auth_header[208] = "";
char provision_line[256] = "";
size_t provision_length = 0;
bool provisioning = false;
bool network_started = false;
bool socket_started = false;
uint32_t socket_attempt_started_ms = 0;
uint32_t socket_retry_after_ms = 0;
bool discard_provision_line = false;
int last_wifi_status = -1;
uint32_t last_wifi_diag_ms = 0;
bool time_sync_started = false;
bool time_sync_ready = false;
uint32_t last_time_sync_diag_ms = 0;
char bridge_uri[256] = "";
constexpr size_t kInboundMessageBytes = 4096;
uint8_t* inbound_message = nullptr;
size_t inbound_length = 0;
size_t inbound_expected = 0;
uint8_t inbound_opcode = 0;

enum : uint8_t {
  kTransportDisconnected = 0,
  kTransportConnected = 1,
  kTransportText = 2,
  kTransportBinary = 3,
  kTransportError = 4,
};

bool send_text(const String& message) {
  if (socket_client == nullptr || !socket_connected) return false;
  return esp_websocket_client_send_text(socket_client, message.c_str(),
                                        static_cast<int>(message.length()),
                                        pdMS_TO_TICKS(750)) == static_cast<int>(message.length());
}

bool request_chat_model(const char* mode) {
  const size_t next = chatModelIndex(mode ? mode : "");
  if (!session_ready || next >= kChatModelCount || !chat_available[next]) return false;
  if (pending_mode[0] != '\0') {
    if (strcmp(mode, pending_mode) == 0) queued_mode[0] = '\0';
    else snprintf(queued_mode, sizeof(queued_mode), "%s", mode);
    snprintf(status_line, sizeof(status_line), "正在切换大脑");
    return true;
  }
  if (strcmp(mode, current_mode) == 0) return true;

  StaticJsonDocument<256> message;
  message["type"] = "mode.set";
  message["session_id"] = session_id;
  const uint32_t request_id = event_sequence++;
  message["event_id"] = request_id;
  message["timestamp_ms"] = millis();
  message["mode"] = mode;
  String encoded;
  serializeJson(message, encoded);
  snprintf(pending_mode, sizeof(pending_mode), "%s", mode);
  pending_mode_since_ms = millis();
  pending_mode_event_id = request_id;
  if (!send_text(encoded)) {
    pending_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    snprintf(status_line, sizeof(status_line), "大脑切换发送失败");
    DEVLOG("MODE_SET_FAILED mode=%s event=%lu reason=send", mode,
           static_cast<unsigned long>(request_id));
    return false;
  }
  snprintf(status_line, sizeof(status_line), "正在切换大脑");
  DEVLOG("MODE_SET_REQUEST mode=%s event=%lu", mode,
         static_cast<unsigned long>(request_id));
  return true;
}

void complete_chat_model_change(const char* mode, int32_t request_id) {
  const size_t index = chatModelIndex(mode ? mode : "");
  if (index >= kChatModelCount || !chat_available[index]) return;
  if (pending_mode[0] != '\0' &&
      ((request_id >= 0 && static_cast<uint32_t>(request_id) != pending_mode_event_id) ||
       strcmp(mode, pending_mode) != 0)) {
    DEVLOG("MODE_SET_ACK_IGNORED mode=%s pending=%s event=%ld expected=%lu", mode, pending_mode,
           static_cast<long>(request_id), static_cast<unsigned long>(pending_mode_event_id));
    return;
  }
  snprintf(current_mode, sizeof(current_mode), "%s", kChatModels[index]);
  selected_chat = index;
  if (pending_mode[0] != '\0' && strcmp(mode, pending_mode) == 0) {
    DEVLOG("MODE_SET_CONFIRMED mode=%s", mode);
    pending_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    snprintf(status_line, sizeof(status_line), "模式已确认");
    if (queued_mode[0] != '\0' && strcmp(queued_mode, current_mode) == 0) queued_mode[0] = '\0';
  } else if (pending_mode[0] != '\0') {
    DEVLOG("MODE_SET_ACK mode=%s pending=%s", mode, pending_mode);
  } else if (pending_mode[0] == '\0') {
    DEVLOG("MODE_SET_CONFIRMED mode=%s source=unsolicited", mode);
  }
}

bool send_binary(const uint8_t* data, size_t length) {
  if (socket_client == nullptr || !socket_connected || length > INT32_MAX) return false;
  return esp_websocket_client_send_bin(socket_client, reinterpret_cast<const char*>(data),
                                       static_cast<int>(length),
                                       pdMS_TO_TICKS(750)) == static_cast<int>(length);
}

void websocket_event_handler(void* argument, esp_event_base_t, int32_t event_id, void* event_data) {
  auto* client = static_cast<C152BridgeClient*>(argument);
  if (event_id == WEBSOCKET_EVENT_CONNECTED) {
    client->onEvent(kTransportConnected, nullptr, 0);
    return;
  }
  if (event_id == WEBSOCKET_EVENT_DISCONNECTED || event_id == WEBSOCKET_EVENT_CLOSED) {
    client->onEvent(kTransportDisconnected, nullptr, 0);
    return;
  }
  if (event_id == WEBSOCKET_EVENT_ERROR) {
    client->onEvent(kTransportError, nullptr, 0);
    return;
  }
  if (event_id != WEBSOCKET_EVENT_DATA || event_data == nullptr || inbound_message == nullptr) return;

  const auto* data = static_cast<const esp_websocket_event_data_t*>(event_data);
  if (data->payload_len < 0 || data->data_len < 0 ||
      static_cast<size_t>(data->payload_len) > kInboundMessageBytes ||
      data->payload_offset < 0 ||
      static_cast<size_t>(data->payload_offset) + static_cast<size_t>(data->data_len) > kInboundMessageBytes ||
      (data->data_len > 0 && data->data_ptr == nullptr)) {
    inbound_length = inbound_expected = 0;
    client->onEvent(kTransportError, nullptr, 0);
    return;
  }
  if (data->payload_offset == 0) {
    inbound_length = 0;
    inbound_expected = static_cast<size_t>(data->payload_len);
    inbound_opcode = data->op_code;
  }
  if (static_cast<size_t>(data->payload_offset) != inbound_length ||
      data->op_code != inbound_opcode) {
    inbound_length = inbound_expected = 0;
    client->onEvent(kTransportError, nullptr, 0);
    return;
  }
  if (data->data_len > 0) {
    memcpy(inbound_message + inbound_length, data->data_ptr, static_cast<size_t>(data->data_len));
    inbound_length += static_cast<size_t>(data->data_len);
  }
  if (inbound_length != inbound_expected) return;
  if (inbound_opcode == 1) {
    client->onEvent(kTransportText, inbound_message, inbound_length);
  } else if (inbound_opcode == 2) {
    client->onEvent(kTransportBinary, inbound_message, inbound_length);
  }
  inbound_length = inbound_expected = 0;
}

bool provisioned() {
  return wifi_ssid[0] != '\0' && device_token[0] != '\0';
}

void start_network(C152BridgeClient* client) {
  if (network_started || !provisioned() || strlen(C152_BRIDGE_HOST) == 0 ||
      strlen(C152_TLS_CA_CERT) == 0) return;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifi_ssid, wifi_password);
  last_wifi_status = static_cast<int>(WiFi.status());
  snprintf(auth_header, sizeof(auth_header), "Authorization: Bearer %s\r\n", device_token);
  snprintf(bridge_uri, sizeof(bridge_uri), "wss://%s:%u%s", C152_BRIDGE_HOST,
           static_cast<unsigned>(C152_BRIDGE_PORT), C152_BRIDGE_PATH);
  snprintf(status_line, sizeof(status_line), "正在连接网络");
  network_started = true;
  devlog_line("BRIDGE_START transport=wss auth=nvs_device_token");
  DEVLOG("BRIDGE_WIFI status=%d\n", last_wifi_status);
}

void load_local_credentials() {
  preferences.begin("c152", false);
  preferences.getString("wifi_ssid", wifi_ssid, sizeof(wifi_ssid));
  preferences.getString("wifi_password", wifi_password, sizeof(wifi_password));
  preferences.getString("device_token", device_token, sizeof(device_token));
}

bool service_configured() {
  return strlen(C152_BRIDGE_HOST) != 0 && strlen(C152_TLS_CA_CERT) != 0;
}

void save_provision_line(const char* line) {
  const char* value = nullptr;
  if (strncmp(line, "wifi.ssid=", 10) == 0) {
    value = line + 10;
    preferences.putString("wifi_ssid", value);
    snprintf(wifi_ssid, sizeof(wifi_ssid), "%s", value);
    Serial.println("BRIDGE_SETUP stored=wifi.ssid");
  } else if (strncmp(line, "wifi.password=", 14) == 0) {
    value = line + 14;
    preferences.putString("wifi_password", value);
    snprintf(wifi_password, sizeof(wifi_password), "%s", value);
    Serial.println("BRIDGE_SETUP stored=wifi.password");
  } else if (strncmp(line, "device.token=", 13) == 0) {
    value = line + 13;
    preferences.putString("device_token", value);
    snprintf(device_token, sizeof(device_token), "%s", value);
    Serial.println("BRIDGE_SETUP stored=device.token");
  } else if (strcmp(line, "device.clear") == 0) {
    preferences.remove("device_token");
    device_token[0] = '\0';
    Serial.println("BRIDGE_SETUP cleared=device.token");
  } else {
    Serial.println("BRIDGE_SETUP rejected=unknown_command");
  }
}

void read_provisioning_input(C152BridgeClient* client) {
  while (Serial.available() > 0) {
    const char ch = static_cast<char>(Serial.read());
    if (ch == '\r') continue;
    if (ch == '\n') {
      if (!discard_provision_line && provision_length > 0) {
        provision_line[provision_length] = '\0';
        if (!provisioning && strcmp(provision_line, "device.setup") == 0) {
          client->openUsbSetup();
          Serial.println("BRIDGE_SETUP usb_setup_open");
        } else if (!provisioning) {
          Serial.println("BRIDGE_SETUP rejected=setup_required");
        } else if (strcmp(provision_line, "device.apply") == 0) {
          if (provisioned() && service_configured()) {
            provisioning = false;
            start_network(client);
          } else {
            snprintf(status_line, sizeof(status_line), "%s", service_configured()
                     ? "请先设置网络和设备授权" : "网络设置已保存，语音服务未配置");
          }
          Serial.println("BRIDGE_SETUP apply_processed");
        } else {
          save_provision_line(provision_line);
        }
        memset(provision_line, 0, sizeof(provision_line));
      }
      provision_length = 0;
      discard_provision_line = false;
    } else if (!discard_provision_line) {
      if (provision_length + 1 < sizeof(provision_line)) {
        provision_line[provision_length++] = ch;
      } else {
        discard_provision_line = true;
        memset(provision_line, 0, sizeof(provision_line));
        Serial.println("BRIDGE_SETUP rejected=line_too_long");
      }
    }
  }
}

void make_turn_id() {
  for (size_t i = 0; i < sizeof(turn_bytes); i += sizeof(uint32_t)) {
    const uint32_t random = esp_random();
    memcpy(turn_bytes + i, &random, sizeof(random));
  }
  snprintf(turn_id, sizeof(turn_id),
           "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           turn_bytes[0], turn_bytes[1], turn_bytes[2], turn_bytes[3],
           turn_bytes[4], turn_bytes[5], turn_bytes[6], turn_bytes[7],
           turn_bytes[8], turn_bytes[9], turn_bytes[10], turn_bytes[11],
           turn_bytes[12], turn_bytes[13], turn_bytes[14], turn_bytes[15]);
}

bool parse_uuid(const char* text, uint8_t* bytes) {
  if (text == nullptr || bytes == nullptr) return false;
  size_t out = 0;
  int high = -1;
  for (const char* p = text; *p; ++p) {
    if (*p == '-') continue;
    const char c = *p;
    int value = c >= '0' && c <= '9' ? c - '0'
        : c >= 'a' && c <= 'f' ? c - 'a' + 10
        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (value < 0) return false;
    if (high < 0) high = value;
    else {
      if (out >= 16) return false;
      bytes[out++] = static_cast<uint8_t>((high << 4) | value);
      high = -1;
    }
  }
  return out == 16 && high < 0;
}

void clear_queues() {
  portENTER_CRITICAL(&queue_mux);
  tx_head = tx_tail = tx_count = 0;
  rx_head = rx_tail = rx_count = 0;
  tx_partial_count = 0;
  portEXIT_CRITICAL(&queue_mux);
}

void write_u32_be(uint8_t* p, uint32_t n) {
  p[0] = static_cast<uint8_t>(n >> 24);
  p[1] = static_cast<uint8_t>(n >> 16);
  p[2] = static_cast<uint8_t>(n >> 8);
  p[3] = static_cast<uint8_t>(n);
}
}  // namespace

C152BridgeClient Bridge;

// ---- observability helpers (logging only; no behaviour change) ----
const char* reset_reason_text() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    default: return "other";
  }
}

void log_heartbeat(bool ws_up) {
  if (millis() - last_heartbeat_ms < 30000) return;
  last_heartbeat_ms = millis();
  size_t txq, rxq;
  portENTER_CRITICAL(&queue_mux);
  txq = tx_count;
  rxq = rx_count;
  portEXIT_CRITICAL(&queue_mux);
  DEVLOG("HB rssi=%d heap=%lu hmin=%lu lblk=%lu psram=%lu up_s=%lu ws=%u rdy=%u ls=%u tts=%u rc=%lu txq=%u rxq=%u",
         WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0,
         static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
         static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
         static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
         static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
         static_cast<unsigned long>(millis() / 1000),
         ws_up ? 1 : 0, session_ready ? 1 : 0, continuous_listen.load() ? 1 : 0,
         tts_active.load() ? 1 : 0, static_cast<unsigned long>(reconnect_count),
         static_cast<unsigned>(txq), static_cast<unsigned>(rxq));
}

// Upload the device ring buffer as a "device.log" control message. At most one
// small message every 400 ms; entries are only removed after a successful send,
// so lines logged while offline are replayed after the next session.ready.
void flush_devlog() {
  if (!session_ready || !socket_connected || devlog_pending() == 0) return;
  if (millis() - last_devlog_flush_ms < 400) return;
  last_devlog_flush_ms = millis();
  DevLogEntry batch[5];
  const size_t n = devlog_peek(batch, 5);
  if (n == 0) return;
  StaticJsonDocument<1536> message;
  message["type"] = "device.log";
  message["session_id"] = session_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  message["boot_id"] = devlog_boot_id();
  const uint32_t dropped = devlog_dropped_take();
  if (dropped > 0) message["dropped"] = dropped;
  JsonArray events = message["events"].to<JsonArray>();
  for (size_t i = 0; i < n; ++i) {
    JsonObject item = events.add<JsonObject>();
    item["t"] = batch[i].t_ms;
    item["n"] = batch[i].seq;
    item["m"] = static_cast<const char*>(batch[i].line);
  }
  String encoded;
  serializeJson(message, encoded);
  if (send_text(encoded)) devlog_commit(n);
}

void* alloc_big(size_t bytes, bool* in_psram) {
  void* p = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p != nullptr) {
    if (in_psram != nullptr) *in_psram = true;
    return p;
  }
  if (in_psram != nullptr) *in_psram = false;
  return heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT);  // fall back to internal RAM
}

bool ensure_buffers() {
  if (tx_queue != nullptr && rx_queue != nullptr && packet != nullptr && inbound_message != nullptr) return true;
  const uint32_t before = ESP.getFreeHeap();
  bool a = false, b = false, c = false, d = false;
  tx_queue = static_cast<Frame*>(alloc_big(sizeof(Frame) * kTxQueueSlots, &a));
  rx_queue = static_cast<Frame*>(alloc_big(sizeof(Frame) * kRxQueueSlots, &b));
  packet = static_cast<uint8_t*>(alloc_big(kPacketBytes, &c));
  inbound_message = static_cast<uint8_t*>(alloc_big(kInboundMessageBytes, &d));
  DEVLOG("MEM_BUFFERS tx=%u rx=%u pkt=%u in=%u psram=%u%u%u%u heap_before=%lu heap_after=%lu",
         static_cast<unsigned>(sizeof(Frame) * kTxQueueSlots), static_cast<unsigned>(sizeof(Frame) * kRxQueueSlots),
         static_cast<unsigned>(kPacketBytes), static_cast<unsigned>(kInboundMessageBytes), a, b, c, d,
         static_cast<unsigned long>(before), static_cast<unsigned long>(ESP.getFreeHeap()));
  return tx_queue != nullptr && rx_queue != nullptr && packet != nullptr && inbound_message != nullptr;
}

void C152BridgeClient::begin() {
  if (!ensure_buffers()) {
    provisioning = true;
    snprintf(status_line, sizeof(status_line), "内存不足");
    devlog_line("BRIDGE_DISABLED reason=buffer_alloc_failed");
    return;
  }
  load_local_credentials();
  if (!service_configured()) {
    provisioning = true;
    snprintf(status_line, sizeof(status_line), "语音服务未配置");
    devlog_line("BRIDGE_DISABLED reason=host_or_ca_missing");
    return;
  }
  if (!provisioned()) {
    provisioning = true;
    snprintf(status_line, sizeof(status_line), "尚未设置网络或设备授权");
    Serial.println("BRIDGE_SETUP send wifi.ssid=..., wifi.password=..., device.token=...; values are not echoed by firmware");
    return;
  }
  start_network(this);
}

void C152BridgeClient::openUsbSetup() {
  if (turn_active) return;
  if (socket_client != nullptr) {
    esp_websocket_client_stop(socket_client);
    esp_websocket_client_destroy(socket_client);
    socket_client = nullptr;
  }
  WiFi.disconnect(false, false);
  network_started = socket_started = false;
  session_ready = false;
  pending_mode[0] = queued_mode[0] = '\0';
  pending_mode_since_ms = 0;
  pending_mode_event_id = 0;
  socket_connected = false;
  hello_pending = false;
  provisioning = true;
  snprintf(status_line, sizeof(status_line), "已打开数据线配网");
}

void C152BridgeClient::clearChatHistory() {
  if (session_ready && !turn_active) sendControl("chat.history.clear");
}

void C152BridgeClient::loop() {
  // Keep a recovery command available over USB even after normal provisioning.
  // This lets service staff reopen setup without relying on a small touch target.
  if (Serial.available() > 0) read_provisioning_input(this);
  if (provisioning) {
    return;
  }
  if (!network_started) return;
  if (session_ready && pending_mode[0] != '\0' &&
      millis() - pending_mode_since_ms >= kModeAckTimeoutMs) {
    DEVLOG("MODE_SET_TIMEOUT requested=%s confirmed=%s", pending_mode, current_mode);
    pending_mode[0] = queued_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    snprintf(status_line, sizeof(status_line), "大脑切换未确认");
  }
  if (WiFi.status() != WL_CONNECTED) {
    const int wifi_status = static_cast<int>(WiFi.status());
    if (wifi_status != last_wifi_status) {
      last_wifi_status = wifi_status;
      DEVLOG("BRIDGE_WIFI status=%d\n", wifi_status);
    }
    if (millis() - last_wifi_diag_ms >= 3000) {
      last_wifi_diag_ms = millis();
      DEVLOG("BRIDGE_WAIT_WIFI status=%d\n", wifi_status);
    }
    session_ready = false;
    pending_mode[0] = queued_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    socket_connected = false;
    turn_active = false;
    continuous_listen = false;
    continuous_ready = false;
    turn_ending = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "正在重连网络");
    return;
  }
  if (last_wifi_status != WL_CONNECTED) {
    last_wifi_status = WL_CONNECTED;
    DEVLOG("BRIDGE_WIFI status=%d\n", last_wifi_status);
  }
  if (!time_sync_started) {
    // Certificate validation checks validity dates. ESP32 has no battery-backed
    // clock, so wait for SNTP before opening a verified TLS connection.
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com", "time.google.com");
    time_sync_started = true;
    last_time_sync_diag_ms = millis();
    snprintf(status_line, sizeof(status_line), "正在校准网络时间");
    devlog_line("BRIDGE_TIME_SYNC_START");
    return;
  }
  time_t current_time = time(nullptr);
  if (current_time < 1700000000) {
    if (millis() - last_time_sync_diag_ms >= 3000) {
      last_time_sync_diag_ms = millis();
      devlog_line("BRIDGE_WAIT_TIME_SYNC");
    }
    snprintf(status_line, sizeof(status_line), "正在校准网络时间");
    return;
  }
  if (!time_sync_ready) {
    time_sync_ready = true;
    devlog_line("BRIDGE_TIME_SYNC_READY");
  }
  if (session_ready && pending_mode[0] == '\0' && queued_mode[0] != '\0') {
    char next_mode[sizeof(queued_mode)];
    snprintf(next_mode, sizeof(next_mode), "%s", queued_mode);
    queued_mode[0] = '\0';
    request_chat_model(next_mode);
  }
  if (socket_started && !socket_connected) {
    const uint32_t now = millis();
    const uint32_t disconnected_at = socket_disconnected_at_ms.load();
    const uint32_t timeout_origin = disconnected_at != 0 ? disconnected_at : socket_attempt_started_ms;
    if (now - timeout_origin >= kSocketAttemptTimeoutMs) {
      // The SDK auto-reconnect can stall after a transient tunnel/TLS failure.
      // Recreate the client from the main loop, never from its event callback.
      devlog_line("BRIDGE_SOCKET_RECYCLE reason=connect_timeout");
      if (socket_client != nullptr) {
        esp_websocket_client_stop(socket_client);
        esp_websocket_client_destroy(socket_client);
        socket_client = nullptr;
      }
      socket_started = false;
      socket_disconnected_at_ms = 0;
      socket_retry_after_ms = now + kSocketRetryDelayMs;
      clear_queues();
      snprintf(status_line, sizeof(status_line), "正在重连语音服务");
      return;
    }
  }
  if (!socket_started && socket_retry_after_ms != 0 &&
      static_cast<int32_t>(millis() - socket_retry_after_ms) < 0) return;
  if (!socket_connected) {
    if (!socket_started) {
      esp_websocket_client_config_t config{};
      config.uri = bridge_uri;
      config.headers = auth_header;
      config.cert_pem = C152_TLS_CA_CERT;
      // This firmware trusts only its dedicated project CA; skip the IP/CN name
      // comparison that this ESP-IDF WebSocket client mishandles for IP URLs.
      // CA-chain validation remains enabled, so public/untrusted certificates fail.
      config.skip_cert_common_name_check = true;
      // TLS certificate verification performs SHA-512 work in the websocket
      // task. The SDK default stack trips its canary on this ESP32-S3 build.
      config.task_stack = 12288;
      // Four-frame packets are 5,141 bytes. Avoid a large internal-RAM socket
      // buffer so the TLS context can coexist with the full-duplex audio task.
      config.buffer_size = 8192;
      config.disable_auto_reconnect = false;
      config.pingpong_timeout_sec = 30;
      socket_client = esp_websocket_client_init(&config);
      if (socket_client == nullptr) {
        snprintf(status_line, sizeof(status_line), "连接模块初始化失败");
        devlog_line("BRIDGE_ERROR stage=client_init result=null");
        return;
      }
      const esp_err_t register_result = esp_websocket_register_events(
          socket_client, WEBSOCKET_EVENT_ANY, websocket_event_handler, this);
      if (register_result != ESP_OK) {
        DEVLOG("BRIDGE_ERROR stage=event_register code=%s\n",
                      esp_err_to_name(register_result));
        esp_websocket_client_destroy(socket_client);
        socket_client = nullptr;
        snprintf(status_line, sizeof(status_line), "连接模块初始化失败");
        return;
      }
      const esp_err_t start_result = esp_websocket_client_start(socket_client);
      if (start_result != ESP_OK) {
        DEVLOG("BRIDGE_ERROR stage=client_start code=%s\n",
                      esp_err_to_name(start_result));
        if (socket_client != nullptr) {
          esp_websocket_client_destroy(socket_client);
          socket_client = nullptr;
        }
        snprintf(status_line, sizeof(status_line), "语音服务启动失败");
        return;
      }
      socket_started = true;
      socket_attempt_started_ms = millis();
      socket_disconnected_at_ms = 0;
      socket_retry_after_ms = 0;
      snprintf(status_line, sizeof(status_line), "正在建立安全连接");
      devlog_line("BRIDGE_SOCKET_START transport=esp_idf_wss");
    }
  }

  if (disconnect_pending.exchange(false) && socket_client != nullptr) {
    esp_websocket_client_close(socket_client, pdMS_TO_TICKS(1000));
  }
  if (hello_pending.exchange(false) && socket_connected) {
    StaticJsonDocument<512> hello;
    hello["type"] = "session.start";
    hello["fw"] = __DATE__ " " __TIME__;
    hello["boot_id"] = devlog_boot_id();
    hello["reset_reason"] = reset_reason_text();
    hello["wifi_rssi"] = WiFi.RSSI();
    hello["free_heap"] = ESP.getFreeHeap();
    hello["reconnects"] = reconnect_count;
    hello["protocol"] = 1;
    hello["event_id"] = event_sequence++;
    hello["timestamp_ms"] = millis();
    hello["device_id"] = C152_DEVICE_ID;
    hello["mode"] = current_mode;
    hello["listen_mode"] = "ptt";
    JsonObject audio = hello["audio"].to<JsonObject>();
    audio["codec"] = "pcm_s16le";
    audio["sample_rate"] = 16000;
    audio["channels"] = 1;
    audio["frame_ms"] = 40;
    String encoded;
    serializeJson(hello, encoded);
    if (!send_text(encoded)) {
      // The WebSocket handshake can complete while its first application frame
      // still fails to enter the transport queue. Don't leave a socket open
      // that the Bridge will time out waiting on; close it so the normal
      // reconnect path creates a fresh connection and session.start event.
      snprintf(status_line, sizeof(status_line), "正在重连语音服务");
      disconnect_pending = true;
      devlog_line("BRIDGE_ERROR code=session_start_send action=close_retry");
    } else {
      devlog_line("BRIDGE_SESSION_START_SENT");
    }
  }

  log_heartbeat(socket_connected.load());
  flush_devlog();

  if (tx_overflow || rx_protocol_error) {
    const bool uplink_overflow = tx_overflow.exchange(false);
    rx_protocol_error = false;
    snprintf(status_line, sizeof(status_line), "语音数据异常，请重试");
    const char* reason = uplink_overflow ? "uplink_queue_overflow" : "downlink_protocol_error";
    DEVLOG("BRIDGE_ERROR code=%s\n", reason);
    interruptTurn(reason);
  }

  if (!session_ready || !turn_active) return;
  size_t batch_count = 0;
  uint32_t batch_sequence = 0;
  portENTER_CRITICAL(&queue_mux);
  // The websocket sender and display renderer share the main loop. A two-frame
  // continuous batch could not keep up when a face frame took 70–100 ms, so the
  // queue overflowed despite the independent microphone task. Four 40 ms
  // frames amortize TLS writes and still bound added batching latency to 160 ms.
  const size_t max_batch_frames = kMaxBatchFrames;
  if (tx_count >= max_batch_frames || (turn_ending && tx_count > 0)) {
    batch_count = min(tx_count, max_batch_frames);
    batch_sequence = tx_sequence;
    for (size_t i = 0; i < batch_count; ++i) {
      memcpy(packet + kHeaderBytes + i * kFrameBytes, tx_queue[tx_tail], kFrameBytes);
      tx_tail = (tx_tail + 1) % kTxQueueSlots;
    }
    tx_count -= batch_count;
    tx_sequence += batch_count;
  }
  portEXIT_CRITICAL(&queue_mux);
  if (batch_count > 0) {
    packet[0] = 1;
    memcpy(packet + 1, turn_bytes, sizeof(turn_bytes));
    write_u32_be(packet + 17, batch_sequence);
    const uint32_t send_started_ms = millis();
    const bool send_ok = send_binary(packet, kHeaderBytes + batch_count * kFrameBytes);
    const uint32_t send_duration_ms = millis() - send_started_ms;
    ++tx_send_calls;
    tx_send_total_ms += send_duration_ms;
    if (send_duration_ms > tx_send_max_ms) tx_send_max_ms = send_duration_ms;
    if (millis() - last_tx_report_ms >= 5000) {
      last_tx_report_ms = millis();
      DEVLOG("TX frames=%lu calls=%lu send_ms_max=%lu send_ms_last=%lu q_hw=%lu ovf=%lu",
             static_cast<unsigned long>(tx_sequence), static_cast<unsigned long>(tx_send_calls),
             static_cast<unsigned long>(tx_send_max_ms), static_cast<unsigned long>(send_duration_ms),
             static_cast<unsigned long>(tx_queue_high_water), static_cast<unsigned long>(tx_overflow_events));
    }
    if (!send_ok) {
      turn_active = false;
      continuous_listen = false;
      continuous_ready = false;
      turn_ending = false;
      clear_queues();
      disconnect_pending = true;
      error_notice_until_ms.store(millis() + 4000);
      snprintf(status_line, sizeof(status_line), "发送失败，正在重连");
      devlog_line("BRIDGE_ERROR code=audio_send");
      return;
    }
  }

  if (turn_ending) {
    bool empty;
    portENTER_CRITICAL(&queue_mux);
    empty = tx_count == 0 && tx_partial_count == 0;
    portEXIT_CRITICAL(&queue_mux);
    if (empty) {
      const char* end_event = continuous_listen.load() ? "listen.stop" : "turn.end";
      if (sendControl(end_event, capture_hold_ms, mic_record_requests,
                      mic_callback_blocks, mic_captured_samples, mic_callback_span_ms)) {
        turn_ending = false;
        if (continuous_listen.exchange(false)) {
          turn_active = false;
          tts_active = false;
          playback_id_valid = false;
          snprintf(status_line, sizeof(status_line), "麦克风已关闭");
        } else {
          snprintf(status_line, sizeof(status_line), "正在等候回应");
        }
      } else {
        turn_active = false;
        turn_ending = false;
        clear_queues();
        disconnect_pending = true;
        error_notice_until_ms.store(millis() + 4000);
        snprintf(status_line, sizeof(status_line), "发送失败，正在重连");
        devlog_line("BRIDGE_ERROR code=turn_end_send");
      }
    }
  }

  // Feed one decoded TTS frame at a time. The caller owns playback timing and
  // must provide a persistent destination buffer until Speaker.isPlaying() ends.
}

bool C152BridgeClient::ready() const { return session_ready; }
bool C152BridgeClient::modeChangePending() const {
  return pending_mode[0] != '\0' || queued_mode[0] != '\0';
}
bool C152BridgeClient::turnActive() const { return turn_active; }
bool C152BridgeClient::ttsActive() const { return tts_active; }
bool C152BridgeClient::ttsPending() const {
  portENTER_CRITICAL(&queue_mux);
  const bool pending = rx_count > 0;
  portEXIT_CRITICAL(&queue_mux);
  return pending;
}
size_t C152BridgeClient::ttsBacklogFrames() const {
  portENTER_CRITICAL(&queue_mux);
  const size_t backlog = rx_count;
  portEXIT_CRITICAL(&queue_mux);
  return backlog;
}
bool C152BridgeClient::errorNoticeActive() const {
  return static_cast<int32_t>(error_notice_until_ms.load() - millis()) > 0;
}

bool C152BridgeClient::startTurn(const char* brain, const char* input_mode) {
  if (!session_ready || turn_active || disconnect_pending || modeChangePending()) return false;
  clear_queues();
  make_turn_id();
  tx_sequence = rx_sequence = 0;
  turn_active = true;
  continuous_listen = false;
  continuous_ready = false;
  playback_id_valid = false;
  tts_active = false;
  turn_ending = false;
  capture_hold_ms = mic_record_requests = mic_callback_blocks = 0;
  mic_captured_samples = mic_callback_span_ms = 0;
  tx_send_calls = tx_send_total_ms = tx_send_max_ms = 0;
  tx_queue_high_water = tx_overflow_events = 0;
  portENTER_CRITICAL(&queue_mux);
  rx_queue_high_water = 0;
  portEXIT_CRITICAL(&queue_mux);
  rx_drop_events = 0;
  rx_protocol_errors = 0;
  rx_protocol_error = false;
  text_line[0] = '\0';
  snprintf(current_mode, sizeof(current_mode), "%s", brain);
  StaticJsonDocument<256> message;
  message["type"] = "turn.start";
  message["session_id"] = session_id;
  message["turn_id"] = turn_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  message["input_mode"] = input_mode;
  message["mode"] = brain;
  String encoded;
  serializeJson(message, encoded);
  if (!send_text(encoded)) {
    turn_active = false;
    turn_ending = false;
    clear_queues();
    disconnect_pending = true;
    error_notice_until_ms.store(millis() + 4000);
    snprintf(status_line, sizeof(status_line), "发送失败，正在重连");
    devlog_line("BRIDGE_ERROR code=turn_start_send");
    return false;
  }
  snprintf(status_line, sizeof(status_line), "正在听");
  DEVLOG("BRIDGE_TURN_START turn_id=%s brain=%s input_mode=%s\n", turn_id, brain, input_mode);
  return true;
}

bool C152BridgeClient::startListening(const char* brain) {
  if (!session_ready || turn_active || disconnect_pending || modeChangePending() || brain == nullptr) return false;
  clear_queues();
  make_turn_id();
  tx_sequence = rx_sequence = 0;
  continuous_listen = true;
  continuous_ready = false;
  turn_active = true;
  tts_active = false;
  turn_ending = false;
  playback_id_valid = false;
  playback_turn_id[0] = '\0';
  tx_send_calls = tx_send_total_ms = tx_send_max_ms = 0;
  tx_queue_high_water = tx_overflow_events = 0;
  rx_drop_events = 0;
  rx_protocol_errors = 0;
  rx_protocol_error = false;
  text_line[0] = '\0';
  snprintf(current_mode, sizeof(current_mode), "%s", brain);
  StaticJsonDocument<256> message;
  message["type"] = "listen.mode.set";
  message["session_id"] = session_id;
  message["stream_id"] = turn_id;
  message["mode"] = "continuous";
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  String encoded;
  serializeJson(message, encoded);
  const uint32_t send_started_ms = millis();
  const bool send_ok = send_text(encoded);
  DEVLOG("LISTEN_CONTROL_SEND ok=%u elapsed_ms=%lu",
         send_ok ? 1 : 0,
         static_cast<unsigned long>(millis() - send_started_ms));
  if (!send_ok) {
    continuous_listen = false;
    continuous_ready = false;
    turn_active = false;
    clear_queues();
    disconnect_pending = true;
    snprintf(status_line, sizeof(status_line), "发送失败，正在重连");
    return false;
  }
  snprintf(status_line, sizeof(status_line), "正在连接语音服务");
  DEVLOG("BRIDGE_LISTEN_REQUEST stream_id=%s brain=%s mode=continuous\n", turn_id, brain);
  return true;
}

void C152BridgeClient::stopListening() {
  if (!turn_active || !continuous_listen || turn_ending) return;
  DuplexAudio.setMicrophoneEnabled(false);
  // Stop accepting new PCM before trimming the backlog. The latest frames are
  // the useful speech tail; discard older queued audio so listen.stop cannot
  // be starved behind more than a second of stale data.
  turn_ending.store(true, std::memory_order_release);
  portENTER_CRITICAL(&queue_mux);
  constexpr size_t kKeepBeforeStop = kMaxBatchFrames - 1;
  size_t dropped = 0;
  while (tx_count > kKeepBeforeStop) {
    tx_tail = (tx_tail + 1) % kTxQueueSlots;
    --tx_count;
    ++dropped;
  }
  if (tx_partial_count > 0) {
    memset(tx_partial + tx_partial_count, 0, (kFrameSamples - tx_partial_count) * sizeof(int16_t));
    memcpy(tx_queue[tx_head], tx_partial, kFrameBytes);
    tx_head = (tx_head + 1) % kTxQueueSlots;
    ++tx_count;
    if (tx_count > tx_queue_high_water) tx_queue_high_water = tx_count;
    tx_partial_count = 0;
  }
  const size_t kept = tx_count;
  portEXIT_CRITICAL(&queue_mux);
  DEVLOG("LISTEN_STOP_QUEUE kept=%u dropped=%u", static_cast<unsigned>(kept),
         static_cast<unsigned>(dropped));
  snprintf(status_line, sizeof(status_line), "正在关闭麦克风");
}

bool C152BridgeClient::continuousListening() const { return continuous_listen.load(); }
bool C152BridgeClient::continuousListeningReady() const { return continuous_ready.load(); }

void C152BridgeClient::setMode(const char* mode) {
  request_chat_model(mode);
}

const char* C152BridgeClient::chatModelText() const {
  if (!session_ready) return "--";
  const size_t index = chatModelIndex(current_mode);
  return index < kChatModelCount && chat_available[index] ? kChatModels[index] : "--";
}

void C152BridgeClient::cycleChatModel() {
  if (!session_ready) return;
  const char* base_mode = queued_mode[0] != '\0' ? queued_mode
                           : pending_mode[0] != '\0' ? pending_mode
                                                     : current_mode;
  size_t current_cycle = kChatModelCount;
  for (size_t i = 0; i < kChatModelCount; ++i) {
    if (strcmp(base_mode, kChatCycleModels[i]) == 0) {
      current_cycle = i;
      break;
    }
  }
  if (current_cycle >= kChatModelCount) return;
  for (size_t offset = 1; offset <= kChatModelCount; ++offset) {
    const char* next_model = kChatCycleModels[(current_cycle + offset) % kChatModelCount];
    const size_t next = chatModelIndex(next_model);
    if (next >= kChatModelCount || !chat_available[next] || strcmp(next_model, base_mode) == 0) continue;
    request_chat_model(next_model);
    return;
  }
}

bool C152BridgeClient::selectChatModel(const char* model) {
  if (!session_ready || model == nullptr) return false;
  const size_t next = chatModelIndex(model);
  if (next >= kChatModelCount || !chat_available[next]) return false;
  return request_chat_model(kChatModels[next]);
}

void C152BridgeClient::pushPcm(const int16_t* samples, size_t count) {
  if (tx_queue == nullptr) return;
  if (!turn_active || turn_ending.load(std::memory_order_acquire) || samples == nullptr) return;
  size_t offset = 0;
  portENTER_CRITICAL(&queue_mux);
  // stopListening() may have run after the fast-path check but before this
  // critical section. Never refill a queue after the user has closed the mic.
  if (turn_ending.load(std::memory_order_acquire)) {
    portEXIT_CRITICAL(&queue_mux);
    return;
  }
  while (offset < count) {
    const size_t copy_count = min(kFrameSamples - tx_partial_count, count - offset);
    memcpy(tx_partial + tx_partial_count, samples + offset, copy_count * sizeof(int16_t));
    tx_partial_count += copy_count;
    offset += copy_count;
    if (tx_partial_count == kFrameSamples) {
      if (tx_count == kTxQueueSlots) {
        tx_overflow = true;
        ++tx_overflow_events;
        break;
      }
      memcpy(tx_queue[tx_head], tx_partial, kFrameBytes);
      tx_head = (tx_head + 1) % kTxQueueSlots;
      ++tx_count;
      if (tx_count > tx_queue_high_water) tx_queue_high_water = tx_count;
      tx_partial_count = 0;
    }
  }
  portEXIT_CRITICAL(&queue_mux);
}

void C152BridgeClient::endTurn(uint32_t hold_ms, uint32_t record_requests,
                               uint32_t callback_blocks, uint32_t captured_samples,
                               uint32_t callback_span_ms) {
  if (!turn_active) return;
  capture_hold_ms = hold_ms;
  mic_record_requests = record_requests;
  mic_callback_blocks = callback_blocks;
  mic_captured_samples = captured_samples;
  mic_callback_span_ms = callback_span_ms;
  turn_ending = true;
  // A partial final frame is padded with silence; payload size stays fixed.
  portENTER_CRITICAL(&queue_mux);
  if (tx_partial_count > 0) {
    memset(tx_partial + tx_partial_count, 0, (kFrameSamples - tx_partial_count) * sizeof(int16_t));
    if (tx_count == kTxQueueSlots) {
      tx_overflow = true;
      ++tx_overflow_events;
    } else {
      memcpy(tx_queue[tx_head], tx_partial, kFrameBytes);
      tx_head = (tx_head + 1) % kTxQueueSlots;
      ++tx_count;
      if (tx_count > tx_queue_high_water) tx_queue_high_water = tx_count;
    }
    tx_partial_count = 0;
  }
  portEXIT_CRITICAL(&queue_mux);
  snprintf(status_line, sizeof(status_line), "正在发送");
}

void C152BridgeClient::interruptTurn(const char* reason) {
  if (continuous_listen.load()) {
    (void)reason;
    stopListening();
    return;
  }
  if (session_ready && turn_active &&
      !sendControl("turn.interrupt", 0, 0, 0, 0, 0, reason)) {
    disconnect_pending = true;
    devlog_line("BRIDGE_ERROR code=turn_interrupt_send");
  }
  turn_active = false;
  tts_active = false;
  turn_ending = false;
  clear_queues();
  snprintf(status_line, sizeof(status_line), "已停止");
}

void C152BridgeClient::reportPlayback(const char* status) {
  if (!session_ready || status == nullptr) return;
  DEVLOG("PLAYBACK status=%s turn=%.8s rx_frames=%lu", status, playback_turn_id,
         static_cast<unsigned long>(rx_audio_frames.load()));
  StaticJsonDocument<320> message;
  message["type"] = "device.playback";
  message["session_id"] = session_id;
  message["turn_id"] = turn_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  message["status"] = status;
  message["rx_drop_events"] = rx_drop_events.load();
  message["rx_protocol_errors"] = rx_protocol_errors.load();
  portENTER_CRITICAL(&queue_mux);
  message["rx_queue_high_water"] = rx_queue_high_water;
  portEXIT_CRITICAL(&queue_mux);
  String encoded;
  serializeJson(message, encoded);
  send_text(encoded);
}

bool C152BridgeClient::takeTtsFrame(int16_t* destination, size_t capacity_samples) {
  if (rx_queue == nullptr) return false;
  if (destination == nullptr || capacity_samples < kFrameSamples) return false;
  bool have_frame = false;
  portENTER_CRITICAL(&queue_mux);
  if (rx_count > 0) {
    memcpy(destination, rx_queue[rx_tail], kFrameBytes);
    rx_tail = (rx_tail + 1) % kRxQueueSlots;
    --rx_count;
    have_frame = true;
  }
  portEXIT_CRITICAL(&queue_mux);
  return have_frame;
}

const char* C152BridgeClient::statusText() const { return status_line; }
const char* C152BridgeClient::textLine() const { return text_line; }
const char* C152BridgeClient::modeText() const { return current_mode; }

bool C152BridgeClient::takeDiagnosticRequest(C152DiagnosticRequest& request) {
  bool available = false;
  portENTER_CRITICAL(&diagnostic_mux);
  if (diagnostic_request_pending) {
    snprintf(request.test_id, sizeof(request.test_id), "%s", pending_diagnostic_id);
    pending_diagnostic_id[0] = '\0';
    diagnostic_request_pending = false;
    available = true;
  }
  portEXIT_CRITICAL(&diagnostic_mux);
  return available;
}

void C152BridgeClient::reportDiagnosticResult(const C152DiagnosticRequest& request,
                                              const C152DiagnosticResult& result) {
  if (!session_ready || !socket_connected) return;
  StaticJsonDocument<768> message;
  message["type"] = "diagnostics.result";
  message["session_id"] = session_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  message["test_id"] = request.test_id;
  message["status"] = result.status;
  message["face_ready"] = result.face_ready;
  message["audio_ready"] = result.audio_ready;
  message["mic_enabled"] = result.mic_enabled;
  message["mic_probe_samples"] = result.mic_samples;
  message["mic_probe_rms"] = result.mic_rms;
  message["mic_probe_peak"] = result.mic_peak;
  message["speaker_samples"] = result.speaker_samples;
  message["speaker_path"] = "i2s_write_only";
  message["haptic_supported"] = result.haptic_supported;
  message["haptic_commanded"] = result.haptic_commanded;
  message["button_a_sampled"] = result.button_a_sampled;
  message["button_b_sampled"] = result.button_b_sampled;
  message["touch_sample_count"] = result.touch_sample_count;
  message["free_heap"] = result.free_heap;
  message["free_psram"] = result.free_psram;
  String encoded;
  serializeJson(message, encoded);
  const bool sent = send_text(encoded);
  DEVLOG("DIAG_RESULT id=%.8s status=%s sent=%u face=%u audio=%u mic_n=%lu mic_rms=%lu spk_n=%lu haptic=%u",
         request.test_id, result.status, sent ? 1 : 0, result.face_ready ? 1 : 0,
         result.audio_ready ? 1 : 0, static_cast<unsigned long>(result.mic_samples),
         static_cast<unsigned long>(result.mic_rms), static_cast<unsigned long>(result.speaker_samples),
         result.haptic_commanded ? 1 : 0);
}

bool C152BridgeClient::sendControl(const char* type, uint32_t hold_ms,
                                   uint32_t record_requests, uint32_t callback_blocks,
                                   uint32_t captured_samples, uint32_t callback_span_ms,
                                   const char* reason) {
  StaticJsonDocument<640> message;
  message["type"] = type;
  message["session_id"] = session_id;
  message["turn_id"] = turn_id;
  if (strcmp(type, "listen.stop") == 0) message["stream_id"] = turn_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  if (strcmp(type, "turn.end") == 0) {
    message["capture_hold_ms"] = hold_ms;
    message["mic_record_requests"] = record_requests;
    message["mic_callback_blocks"] = callback_blocks;
    message["mic_captured_samples"] = captured_samples;
    message["mic_callback_span_ms"] = callback_span_ms;
    message["tx_send_calls"] = tx_send_calls;
    message["tx_send_total_ms"] = tx_send_total_ms;
    message["tx_send_max_ms"] = tx_send_max_ms;
    message["tx_queue_high_water"] = tx_queue_high_water;
    message["tx_overflow_events"] = tx_overflow_events;
  } else if (strcmp(type, "turn.interrupt") == 0) {
    message["reason"] = reason == nullptr ? "unspecified" : reason;
    message["tx_send_calls"] = tx_send_calls;
    message["tx_send_total_ms"] = tx_send_total_ms;
    message["tx_send_max_ms"] = tx_send_max_ms;
    message["tx_queue_high_water"] = tx_queue_high_water;
    message["tx_overflow_events"] = tx_overflow_events;
    message["tx_sequence"] = tx_sequence;
    portENTER_CRITICAL(&queue_mux);
    message["tx_frames_pending"] = tx_count;
    message["rx_queue_high_water"] = rx_queue_high_water;
    portEXIT_CRITICAL(&queue_mux);
    message["rx_drop_events"] = rx_drop_events.load();
    message["rx_protocol_errors"] = rx_protocol_errors.load();
  }
  String encoded;
  serializeJson(message, encoded);
  const bool sent = send_text(encoded);
  DEVLOG("TX_CTRL type=%s ok=%u stm=%.8s", type, sent ? 1 : 0, turn_id);
  return sent;
}

void C152BridgeClient::onEvent(uint8_t type, uint8_t* payload, size_t length) {
  if (type == kTransportConnected) {
    socket_connected = true;
    socket_disconnected_at_ms = 0;
    session_ready = false;
    pending_mode[0] = queued_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    hello_pending = true;
    ++reconnect_count;
    DEVLOG("BRIDGE_SOCKET_CONNECTED n=%lu rssi=%d heap=%lu", static_cast<unsigned long>(reconnect_count),
           WiFi.RSSI(), static_cast<unsigned long>(ESP.getFreeHeap()));
    snprintf(status_line, sizeof(status_line), "正在连接语音服务");
  } else if (type == kTransportDisconnected) {
    socket_connected = false;
    uint32_t first_disconnect = 0;
    socket_disconnected_at_ms.compare_exchange_strong(first_disconnect, millis());
    session_ready = false;
    pending_mode[0] = queued_mode[0] = '\0';
    pending_mode_since_ms = 0;
    pending_mode_event_id = 0;
    hello_pending = false;
    turn_active = turn_ending = false;
    continuous_listen = false;
    continuous_ready = false;
    tts_active = false;
    playback_id_valid = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "语音连接已断开");
    devlog_line("BRIDGE_SOCKET_DISCONNECTED");
  } else if (type == kTransportError) {
    snprintf(status_line, sizeof(status_line), "安全连接失败，正在重试");
    devlog_line("BRIDGE_SOCKET_ERROR");
  } else if (type == kTransportText) {
    processControl(payload, length);
  } else if (type == kTransportBinary) {
    if (length < kHeaderBytes || payload[0] != 2) {
      rx_protocol_error = true;
      ++rx_protocol_errors;
      return;
    }
    if (!turn_active) return;
    const uint8_t* expected_audio_id = continuous_listen.load()
        ? playback_turn_bytes : turn_bytes;
    if (continuous_listen.load() && !playback_id_valid) return;
    if (memcmp(payload + 1, expected_audio_id, sizeof(turn_bytes)) != 0) return;
    const uint32_t sequence = (static_cast<uint32_t>(payload[17]) << 24) |
                              (static_cast<uint32_t>(payload[18]) << 16) |
                              (static_cast<uint32_t>(payload[19]) << 8) |
                              payload[20];
    if (sequence != rx_sequence++ || length != kHeaderBytes + kFrameBytes) {
      rx_protocol_error = true;
      ++rx_protocol_errors;
      return;
    }
    portENTER_CRITICAL(&queue_mux);
    if (rx_count < kRxQueueSlots) {
      memcpy(rx_queue[rx_head], payload + kHeaderBytes, kFrameBytes);
      rx_head = (rx_head + 1) % kRxQueueSlots;
      ++rx_count;
      ++rx_audio_frames;
      if (rx_count > rx_queue_high_water) rx_queue_high_water = rx_count;
    } else {
      // A short scheduling stall must not cancel an otherwise valid reply.
      // Drop one frame and preserve sequence tracking so later audio continues.
      ++rx_drop_events;
    }
    portEXIT_CRITICAL(&queue_mux);
  }
}

void C152BridgeClient::processControl(const uint8_t* payload, size_t length) {
  StaticJsonDocument<768> message;
  if (deserializeJson(message, payload, length)) {
    snprintf(status_line, sizeof(status_line), "语音消息异常");
    return;
  }
  const char* type = message["type"] | "";
  const char* message_turn = message["turn_id"] | "";
  if (strcmp(type, "diagnostics.run") == 0) {
    const char* requested_session = message["session_id"] | "";
    const char* test_id = message["test_id"] | "";
    const char* profile = message["profile"] | "";
    uint8_t parsed_id[16];
    if (!session_ready || strcmp(requested_session, session_id) != 0 ||
        strcmp(profile, "safe_hardware") != 0 || !parse_uuid(test_id, parsed_id)) {
      DEVLOG("DIAG_REQUEST_REJECT reason=invalid_session_profile_or_id");
      return;
    }
    portENTER_CRITICAL(&diagnostic_mux);
    if (!diagnostic_request_pending) {
      snprintf(pending_diagnostic_id, sizeof(pending_diagnostic_id), "%s", test_id);
      diagnostic_request_pending = true;
    }
    portEXIT_CRITICAL(&diagnostic_mux);
    DEVLOG("DIAG_REQUEST_ACCEPT id=%.8s", test_id);
    return;
  }
  if (strcmp(type, "asr.partial") != 0 && strcmp(type, "assistant.text.delta") != 0) {
    DEVLOG("RX type=%s turn=%.8s stm=%.8s code=%s", type, message_turn,
           static_cast<const char*>(message["stream_id"] | ""),
           static_cast<const char*>(message["code"] | static_cast<const char*>(message["reason"] | "")));
  }
  const bool per_turn = strcmp(type, "asr.partial") == 0 || strcmp(type, "asr.final") == 0 ||
                        strcmp(type, "assistant.text.delta") == 0 || strcmp(type, "assistant.ack") == 0 ||
                        strcmp(type, "tts.start") == 0 || strcmp(type, "tts.end") == 0 ||
                        strcmp(type, "turn.completed") == 0 || strcmp(type, "turn.error") == 0;
  if (per_turn && !continuous_listen.load() &&
      (message_turn[0] == '\0' || strcmp(message_turn, turn_id) != 0)) return;
  if (strcmp(type, "session.ready") == 0) {
    if ((message["protocol"] | 1) != 1) {
      snprintf(status_line, sizeof(status_line), "语音协议不兼容");
      disconnect_pending = true;
      return;
    }
    const char* received_session = message["session_id"] | "";
    if (received_session[0] == '\0') {
      snprintf(status_line, sizeof(status_line), "语音会话不可用");
      return;
    }
    snprintf(session_id, sizeof(session_id), "%s", received_session);
    selected_chat = 0;
    for (bool& available : chat_available) available = false;
    JsonArrayConst modes = message["supported_modes"].as<JsonArrayConst>();
    if (modes.isNull()) modes = message["chat_models"].as<JsonArrayConst>();
    for (JsonVariantConst model : modes) {
      const size_t index = chatModelIndex(model | "");
      if (index < kChatModelCount) chat_available[index] = true;
    }
    session_ready = true;
    const size_t current = chatModelIndex(current_mode);
    if (current >= kChatModelCount || !chat_available[current]) {
      for (size_t i = 0; i < kChatModelCount; ++i) {
        const size_t candidate = chatModelIndex(kChatCycleModels[i]);
        if (candidate < kChatModelCount && chat_available[candidate]) {
          snprintf(current_mode, sizeof(current_mode), "%s", kChatCycleModels[i]);
          selected_chat = candidate;
          break;
        }
      }
    }
    snprintf(status_line, sizeof(status_line), "可以说话");
    DEVLOG("BRIDGE_SESSION_READY sid=%.8s", session_id);
  } else if (strcmp(type, "chat.history.cleared") == 0) {
    text_line[0] = '\0';
    snprintf(status_line, sizeof(status_line), "已清除对话记忆");
  } else if (strcmp(type, "chat.model.updated") == 0 || strcmp(type, "mode.updated") == 0) {
    if (!session_ready || strcmp(message["session_id"] | "", session_id) != 0) return;
    const char* value = strcmp(type, "mode.updated") == 0
                            ? (message["mode"] | "")
                            : (message["model"] | "");
    complete_chat_model_change(value, message["request_event_id"] | -1);
  } else if (strcmp(type, "turn.accepted") == 0) {
    snprintf(status_line, sizeof(status_line), "正在处理");
  } else if (strcmp(type, "listen.accepted") == 0 || strcmp(type, "listen.ready") == 0) {
    const char* received_stream = message["stream_id"] | "";
    if (strcmp(received_stream, turn_id) != 0) {
      DEVLOG("LISTEN_ACK_REJECT type=%s got=%.8s expected=%.8s", type,
             received_stream, turn_id);
      return;
    }
    if (strcmp(type, "listen.ready") == 0) {
      continuous_ready = true;
      snprintf(status_line, sizeof(status_line), "麦克风已开启");
      DEVLOG("LISTEN_READY_ACCEPT stream=%.8s", received_stream);
    } else {
      snprintf(status_line, sizeof(status_line), "正在连接语音服务");
      DEVLOG("LISTEN_ACCEPTED stream=%.8s", received_stream);
    }
  } else if (strcmp(type, "listen.stopped") == 0) {
    if (strcmp(message["stream_id"] | "", turn_id) != 0) return;
    continuous_listen = false;
    continuous_ready = false;
    turn_active = false;
    tts_active = false;
    playback_id_valid = false;
    snprintf(status_line, sizeof(status_line), "麦克风已关闭");
  } else if (strcmp(type, "listen.error") == 0) {
    if (strcmp(message["stream_id"] | "", turn_id) != 0) return;
    continuous_listen = false;
    continuous_ready = false;
    turn_active = false;
    tts_active = false;
    playback_id_valid = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "连续语音暂不可用");
    error_notice_until_ms.store(millis() + 4000);
  } else if (strcmp(type, "asr.partial") == 0 || strcmp(type, "asr.final") == 0 ||
             strcmp(type, "assistant.text.delta") == 0) {
    const char* text = message["text"] | "";
    if (strcmp(type, "assistant.text.delta") == 0) {
      const size_t used = strlen(text_line);
      if (used < sizeof(text_line) - 1) strncat(text_line, text, sizeof(text_line) - used - 1);
    } else {
      snprintf(text_line, sizeof(text_line), "%s", text);
    }
    // Never print transcript or user audio content to the serial log.
    DEVLOG("BRIDGE_TEXT type=%s\n", type);
    if (strcmp(type, "assistant.text.delta") == 0) {
      snprintf(status_line, sizeof(status_line), "正在回应");
    } else {
      snprintf(status_line, sizeof(status_line), "%s",
               strcmp(type, "asr.final") == 0 ? "正在思考" : "正在识别");
    }
  } else if (strcmp(type, "assistant.ack") == 0 || strcmp(type, "work.accepted") == 0) {
    snprintf(status_line, sizeof(status_line), "已收到");
    DEVLOG("BRIDGE_ACK type=%s\n", type);
  } else if (strcmp(type, "tts.start") == 0) {
    if (continuous_listen.load()) {
      if (!parse_uuid(message_turn, playback_turn_bytes)) return;
      snprintf(playback_turn_id, sizeof(playback_turn_id), "%s", message_turn);
      playback_id_valid = true;
      rx_sequence = 0;
      portENTER_CRITICAL(&queue_mux);
      rx_head = rx_tail = rx_count = 0;
      rx_queue_high_water = 0;
      portEXIT_CRITICAL(&queue_mux);
    }
    rx_audio_frames = 0;
    tts_active = true;
    snprintf(status_line, sizeof(status_line), "正在回应");
  } else if (strcmp(type, "turn.completed") == 0 || strcmp(type, "tts.end") == 0) {
    if (strcmp(type, "tts.end") == 0) {
      DEVLOG("TTS_RX frames=%lu drops=%lu q_hw=%lu", static_cast<unsigned long>(rx_audio_frames.load()),
             static_cast<unsigned long>(rx_drop_events.load()), static_cast<unsigned long>(rx_queue_high_water));
    }
    tts_active = false;
    if (strcmp(type, "turn.completed") == 0 && !continuous_listen.load()) {
      turn_active = false;
      snprintf(status_line, sizeof(status_line), "可以说话");
    }
  } else if (strcmp(type, "tts.cancelled") == 0) {
    if (strcmp(message_turn, playback_turn_id) != 0) return;
    playback_id_valid = false;
    tts_active = false;
    portENTER_CRITICAL(&queue_mux);
    rx_head = rx_tail = rx_count = 0;
    portEXIT_CRITICAL(&queue_mux);
    snprintf(status_line, sizeof(status_line), "正在聆听");
  } else if (strcmp(type, "work.progress") == 0) {
    snprintf(status_line, sizeof(status_line), "任务有进展");
  } else if (strcmp(type, "work.completed") == 0) {
    snprintf(status_line, sizeof(status_line), "任务已完成");
  } else if (strcmp(type, "turn.error") == 0) {
    const char* code = message["code"] | "";
    const bool has_spoken_status = strcmp(code, "brain_unavailable") == 0;
    const bool notice_audio = message["notice_audio"] | false;
    turn_active = false;
    tts_active = false;
    // The Bridge may send a spoken brain-failure notice immediately before
    // turn.error. Preserve those already-received TTS frames so this status
    // event does not truncate audible feedback. If the provider emitted no
    // audio, discard any stale frames instead of preserving an empty/old queue.
    if (!has_spoken_status || !notice_audio) clear_queues();
    if (has_spoken_status) {
      snprintf(status_line, sizeof(status_line), "大脑暂不可用");
    } else if (strcmp(code, "audio_empty") == 0 || strcmp(code, "asr_empty") == 0) {
      snprintf(status_line, sizeof(status_line), "没听清，再按住说");
    } else if (strcmp(code, "provider_unavailable") == 0) {
      snprintf(status_line, sizeof(status_line), "对话服务暂不可用");
    } else if (strcmp(code, "voice_output_missing") == 0) {
      snprintf(status_line, sizeof(status_line), "回复没播出来，请重试");
    } else {
      snprintf(status_line, sizeof(status_line), "语音服务遇到问题，请重试");
    }
    error_notice_until_ms.store(millis() + 4000);
  } else if (strcmp(type, "error") == 0) {
    if (message_turn[0] != '\0' && strcmp(message_turn, turn_id) != 0) return;
    const bool belongs_to_turn = message_turn[0] != '\0';
    if (belongs_to_turn) {
      turn_active = false;
      tts_active = false;
      turn_ending = false;
      clear_queues();
    }
    const char* code = message["code"] | "";
    if (strcmp(code, "turn_already_active") == 0) {
      // Discard a stale server-side turn before accepting another PTT request.
      disconnect_pending = true;
      snprintf(status_line, sizeof(status_line), "正在重置语音连接");
    } else if (strcmp(code, "turn_missing") == 0 ||
               strcmp(code, "audio_sequence_invalid") == 0 ||
               strcmp(code, "audio_backpressure") == 0) {
      snprintf(status_line, sizeof(status_line), "本轮发送中断，请重试");
    } else {
      snprintf(status_line, sizeof(status_line), "语音通信异常，请重试");
    }
    error_notice_until_ms.store(millis() + 4000);
    DEVLOG("BRIDGE_ERROR code=%s\n", code[0] ? code : "unspecified");
  } else if (strcmp(type, "turn.cancelled") == 0) {
    if (message_turn[0] == '\0' || strcmp(message_turn, turn_id) != 0 || !turn_active) return;
    turn_active = false;
    tts_active = false;
    turn_ending = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "本轮已停止");
  } else if (strcmp(type, "work.blocked") == 0) {
    snprintf(status_line, sizeof(status_line), "服务暂不可用");
  }
}
