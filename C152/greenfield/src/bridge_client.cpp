#include "bridge_client.h"

#include <ArduinoJson.h>
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <cstring>
#include <atomic>

#include "bridge_config.h"

namespace {
constexpr size_t kFrameSamples = 640;  // 40 ms @ 16 kHz mono
constexpr size_t kFrameBytes = kFrameSamples * sizeof(int16_t);
constexpr size_t kHeaderBytes = 21;
constexpr size_t kTxQueueSlots = 16;  // 640 ms back-pressure budget
constexpr size_t kRxQueueSlots = 8;

WebSocketsClient socket;
Preferences preferences;
portMUX_TYPE queue_mux = portMUX_INITIALIZER_UNLOCKED;
int16_t tx_queue[kTxQueueSlots][kFrameSamples];
int16_t rx_queue[kRxQueueSlots][kFrameSamples];
size_t tx_head = 0, tx_tail = 0, tx_count = 0;
size_t rx_head = 0, rx_tail = 0, rx_count = 0;
int16_t tx_partial[kFrameSamples];
size_t tx_partial_count = 0;
uint8_t packet[kHeaderBytes + kFrameBytes];
uint8_t turn_bytes[16]{};
char turn_id[37]{};
char session_id[64] = "";
char current_mode[12] = "auto";
char text_line[112] = "";
uint32_t event_sequence = 0;
uint32_t tx_sequence = 0;
uint32_t rx_sequence = 0;
bool socket_connected = false;
bool session_ready = false;
std::atomic<bool> turn_active{false};
bool turn_ending = false;
std::atomic<bool> tx_overflow{false};
std::atomic<bool> rx_overflow{false};
char status_line[48] = "OFFLINE / configure Bridge";
char wifi_ssid[64] = "";
char wifi_password[96] = "";
char device_token[160] = "";
char auth_header[208] = "";
char provision_line[256] = "";
size_t provision_length = 0;
bool provisioning = false;
bool network_started = false;

bool provisioned() {
  return wifi_ssid[0] != '\0' && device_token[0] != '\0';
}

void start_network(C152BridgeClient* client) {
  if (network_started || !provisioned() || strlen(C152_BRIDGE_HOST) == 0 ||
      strlen(C152_TLS_CA_CERT) == 0) return;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifi_ssid, wifi_password);
  socket.setReconnectInterval(5000);
  // WebSocketsClient keeps this pointer instead of copying the header.
  snprintf(auth_header, sizeof(auth_header), "Authorization: Bearer %s\r\n", device_token);
  socket.setExtraHeaders(auth_header);
  socket.onEvent([client](WStype_t type, uint8_t* payload, size_t length) {
    client->onEvent(static_cast<uint8_t>(type), payload, length);
  });
  snprintf(status_line, sizeof(status_line), "WIFI / connecting");
  network_started = true;
  Serial.println("BRIDGE_START transport=wss auth=nvs_device_token");
}

void load_local_credentials() {
  preferences.begin("c152", false);
  preferences.getString("wifi_ssid", wifi_ssid, sizeof(wifi_ssid));
  preferences.getString("wifi_password", wifi_password, sizeof(wifi_password));
  preferences.getString("device_token", device_token, sizeof(device_token));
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
      provision_line[provision_length] = '\0';
      if (provision_length > 0) save_provision_line(provision_line);
      provision_length = 0;
      if (provisioned()) {
        provisioning = false;
        start_network(client);
      }
    } else if (provision_length + 1 < sizeof(provision_line)) {
      provision_line[provision_length++] = ch;
    } else {
      provision_length = 0;
      Serial.println("BRIDGE_SETUP rejected=line_too_long");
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

void C152BridgeClient::begin() {
  load_local_credentials();
  if (strlen(C152_BRIDGE_HOST) == 0 || strlen(C152_TLS_CA_CERT) == 0) {
    snprintf(status_line, sizeof(status_line), "SETUP / Bridge config missing");
    Serial.println("BRIDGE_DISABLED reason=host_or_ca_missing");
    return;
  }
  if (!provisioned()) {
    provisioning = true;
    snprintf(status_line, sizeof(status_line), "SETUP / provision by USB");
    Serial.println("BRIDGE_SETUP send wifi.ssid=..., wifi.password=..., device.token=...; values are not echoed by firmware");
    return;
  }
  start_network(this);
}

void C152BridgeClient::loop() {
  if (provisioning) {
    read_provisioning_input(this);
    return;
  }
  if (!network_started) return;
  if (WiFi.status() != WL_CONNECTED) {
    session_ready = false;
    socket_connected = false;
    turn_active = false;
    turn_ending = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "WIFI / reconnecting");
    return;
  }
  if (!socket_connected) {
    // The configured CA bundle is required; never use an insecure TLS client
    // for an authenticated audio channel.
    static bool socket_started = false;
    if (!socket_started) {
      socket.beginSslWithCA(C152_BRIDGE_HOST, C152_BRIDGE_PORT, C152_BRIDGE_PATH,
                            C152_TLS_CA_CERT);
      socket_started = true;
    }
  }
  socket.loop();

  if (tx_overflow || rx_overflow) {
    tx_overflow = rx_overflow = false;
    snprintf(status_line, sizeof(status_line), "ERROR / audio queue full");
    Serial.println("BRIDGE_ERROR code=audio_queue_overflow");
    interruptTurn();
  }

  if (!session_ready || !turn_active) return;
  for (size_t sent = 0; sent < 4; ++sent) {
    bool have_frame = false;
    portENTER_CRITICAL(&queue_mux);
    if (tx_count > 0) {
      memcpy(packet + kHeaderBytes, tx_queue[tx_tail], kFrameBytes);
      tx_tail = (tx_tail + 1) % kTxQueueSlots;
      --tx_count;
      have_frame = true;
    }
    portEXIT_CRITICAL(&queue_mux);
    if (!have_frame) break;
    packet[0] = 1;
    memcpy(packet + 1, turn_bytes, sizeof(turn_bytes));
    write_u32_be(packet + 17, tx_sequence++);
    if (!socket.sendBIN(packet, kHeaderBytes + kFrameBytes)) {
      snprintf(status_line, sizeof(status_line), "ERROR / upload failed");
      interruptTurn();
      return;
    }
  }

  if (turn_ending) {
    bool empty;
    portENTER_CRITICAL(&queue_mux);
    empty = tx_count == 0 && tx_partial_count == 0;
    portEXIT_CRITICAL(&queue_mux);
    if (empty) {
      sendControl("turn.end");
      turn_ending = false;
      snprintf(status_line, sizeof(status_line), "WAIT / Hermes reply");
    }
  }

  // Feed one decoded TTS frame at a time. The caller owns playback timing and
  // must provide a persistent destination buffer until Speaker.isPlaying() ends.
}

bool C152BridgeClient::ready() const { return session_ready; }
bool C152BridgeClient::turnActive() const { return turn_active; }

bool C152BridgeClient::startTurn(const char* mode) {
  if (!session_ready || turn_active) return false;
  clear_queues();
  make_turn_id();
  tx_sequence = rx_sequence = 0;
  turn_active = true;
  turn_ending = false;
  text_line[0] = '\0';
  snprintf(current_mode, sizeof(current_mode), "%s", mode);
  StaticJsonDocument<256> message;
  message["type"] = "turn.start";
  message["session_id"] = session_id;
  message["turn_id"] = turn_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  message["input_mode"] = "ptt";
  message["mode"] = mode;
  String encoded;
  serializeJson(message, encoded);
  socket.sendTXT(encoded);
  snprintf(status_line, sizeof(status_line), "LISTENING / live stream");
  Serial.printf("BRIDGE_TURN_START turn_id=%s mode=%s\n", turn_id, mode);
  return true;
}

void C152BridgeClient::setMode(const char* mode) {
  if (strcmp(mode, "auto") != 0 && strcmp(mode, "work") != 0 && strcmp(mode, "companion") != 0) return;
  snprintf(current_mode, sizeof(current_mode), "%s", mode);
  if (session_ready) {
    StaticJsonDocument<192> message;
    message["type"] = "mode.set";
    message["session_id"] = session_id;
    message["event_id"] = event_sequence++;
    message["timestamp_ms"] = millis();
    message["mode"] = current_mode;
    String encoded;
    serializeJson(message, encoded);
    socket.sendTXT(encoded);
  }
  snprintf(status_line, sizeof(status_line), "MODE / %s", current_mode);
}

void C152BridgeClient::pushPcm(const int16_t* samples, size_t count) {
  if (!turn_active || samples == nullptr) return;
  size_t offset = 0;
  portENTER_CRITICAL(&queue_mux);
  while (offset < count) {
    const size_t copy_count = min(kFrameSamples - tx_partial_count, count - offset);
    memcpy(tx_partial + tx_partial_count, samples + offset, copy_count * sizeof(int16_t));
    tx_partial_count += copy_count;
    offset += copy_count;
    if (tx_partial_count == kFrameSamples) {
      if (tx_count == kTxQueueSlots) {
        tx_overflow = true;
        break;
      }
      memcpy(tx_queue[tx_head], tx_partial, kFrameBytes);
      tx_head = (tx_head + 1) % kTxQueueSlots;
      ++tx_count;
      tx_partial_count = 0;
    }
  }
  portEXIT_CRITICAL(&queue_mux);
}

void C152BridgeClient::endTurn() {
  if (!turn_active) return;
  turn_ending = true;
  // A partial final frame is padded with silence; payload size stays fixed.
  portENTER_CRITICAL(&queue_mux);
  if (tx_partial_count > 0) {
    memset(tx_partial + tx_partial_count, 0, (kFrameSamples - tx_partial_count) * sizeof(int16_t));
    if (tx_count == kTxQueueSlots) {
      tx_overflow = true;
    } else {
      memcpy(tx_queue[tx_head], tx_partial, kFrameBytes);
      tx_head = (tx_head + 1) % kTxQueueSlots;
      ++tx_count;
    }
    tx_partial_count = 0;
  }
  portEXIT_CRITICAL(&queue_mux);
  snprintf(status_line, sizeof(status_line), "UPLOADING / finishing turn");
}

void C152BridgeClient::interruptTurn() {
  if (session_ready && turn_active) sendControl("turn.interrupt");
  turn_active = false;
  turn_ending = false;
  clear_queues();
  snprintf(status_line, sizeof(status_line), "STOPPED / turn interrupted");
}

bool C152BridgeClient::takeTtsFrame(int16_t* destination, size_t capacity_samples) {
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

void C152BridgeClient::sendControl(const char* type) {
  StaticJsonDocument<192> message;
  message["type"] = type;
  message["session_id"] = session_id;
  message["turn_id"] = turn_id;
  message["event_id"] = event_sequence++;
  message["timestamp_ms"] = millis();
  String encoded;
  serializeJson(message, encoded);
  socket.sendTXT(encoded);
}

void C152BridgeClient::onEvent(uint8_t type, uint8_t* payload, size_t length) {
  const auto event = static_cast<WStype_t>(type);
  if (event == WStype_CONNECTED) {
    socket_connected = true;
    StaticJsonDocument<256> hello;
    hello["type"] = "session.start";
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
    socket.sendTXT(encoded);
    snprintf(status_line, sizeof(status_line), "BRIDGE / negotiating");
  } else if (event == WStype_DISCONNECTED) {
    socket_connected = session_ready = false;
    turn_active = turn_ending = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "OFFLINE / Bridge lost");
  } else if (event == WStype_TEXT) {
    processControl(payload, length);
  } else if (event == WStype_BIN) {
    if (length < kHeaderBytes || payload[0] != 2) {
      rx_overflow = true;
      return;
    }
    if (!turn_active) return;
    if (memcmp(payload + 1, turn_bytes, sizeof(turn_bytes)) != 0) return;
    const uint32_t sequence = (static_cast<uint32_t>(payload[17]) << 24) |
                              (static_cast<uint32_t>(payload[18]) << 16) |
                              (static_cast<uint32_t>(payload[19]) << 8) |
                              payload[20];
    if (sequence != rx_sequence++ || length != kHeaderBytes + kFrameBytes) {
      rx_overflow = true;
      return;
    }
    portENTER_CRITICAL(&queue_mux);
    if (rx_count < kRxQueueSlots) {
      memcpy(rx_queue[rx_head], payload + kHeaderBytes, kFrameBytes);
      rx_head = (rx_head + 1) % kRxQueueSlots;
      ++rx_count;
    } else {
      rx_overflow = true;
    }
    portEXIT_CRITICAL(&queue_mux);
  }
}

void C152BridgeClient::processControl(const uint8_t* payload, size_t length) {
  StaticJsonDocument<768> message;
  if (deserializeJson(message, payload, length)) {
    snprintf(status_line, sizeof(status_line), "ERROR / bad Bridge frame");
    return;
  }
  const char* type = message["type"] | "";
  const char* message_turn = message["turn_id"] | "";
  const bool per_turn = strcmp(type, "asr.partial") == 0 || strcmp(type, "asr.final") == 0 ||
                        strcmp(type, "assistant.text.delta") == 0 || strcmp(type, "assistant.ack") == 0 ||
                        strcmp(type, "tts.start") == 0 || strcmp(type, "tts.end") == 0 ||
                        strcmp(type, "turn.completed") == 0 || strcmp(type, "turn.error") == 0;
  if (per_turn && (message_turn[0] == '\0' || strcmp(message_turn, turn_id) != 0)) return;
  if (strcmp(type, "session.ready") == 0) {
    if ((message["protocol"] | 1) != 1) {
      snprintf(status_line, sizeof(status_line), "ERROR / protocol mismatch");
      socket.disconnect();
      return;
    }
    const char* received_session = message["session_id"] | "";
    if (received_session[0] == '\0') {
      snprintf(status_line, sizeof(status_line), "ERROR / missing session id");
      return;
    }
    snprintf(session_id, sizeof(session_id), "%s", received_session);
    session_ready = true;
    snprintf(status_line, sizeof(status_line), "READY / hold A to talk");
    Serial.println("BRIDGE_SESSION_READY");
  } else if (strcmp(type, "turn.accepted") == 0) {
    snprintf(status_line, sizeof(status_line), "LISTENING / streaming");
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
    Serial.printf("BRIDGE_TEXT type=%s\n", type);
    if (strcmp(type, "assistant.text.delta") == 0) {
      snprintf(status_line, sizeof(status_line), "REPLY / Hermes text");
    } else {
      snprintf(status_line, sizeof(status_line), "%s",
               strcmp(type, "asr.final") == 0 ? "THINKING / Hermes" : "LISTENING / text received");
    }
  } else if (strcmp(type, "assistant.ack") == 0 || strcmp(type, "work.accepted") == 0) {
    snprintf(status_line, sizeof(status_line), "ACK / request accepted");
    Serial.printf("BRIDGE_ACK type=%s\n", type);
  } else if (strcmp(type, "tts.start") == 0) {
    snprintf(status_line, sizeof(status_line), "PLAYING / Hermes voice");
  } else if (strcmp(type, "turn.completed") == 0 || strcmp(type, "tts.end") == 0) {
    if (strcmp(type, "turn.completed") == 0) {
      turn_active = false;
      snprintf(status_line, sizeof(status_line), "READY / hold A to talk");
    }
  } else if (strcmp(type, "work.progress") == 0) {
    snprintf(status_line, sizeof(status_line), "WORK / progress update");
  } else if (strcmp(type, "work.completed") == 0) {
    snprintf(status_line, sizeof(status_line), "WORK / completed");
  } else if (strcmp(type, "turn.error") == 0) {
    turn_active = false;
    clear_queues();
    snprintf(status_line, sizeof(status_line), "ERROR / turn failed");
  } else if (strcmp(type, "work.blocked") == 0) {
    snprintf(status_line, sizeof(status_line), "ERROR / Bridge blocked");
  }
}
