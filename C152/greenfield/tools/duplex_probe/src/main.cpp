// Hardware probe for the M5Stack StopWatch shared-clock, full-duplex audio path.
// A enables continuous capture. B plays a short, low-level tone while capture
// remains active. This is diagnostic firmware, not the production application.

#include <M5Unified.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace {
constexpr i2s_port_t kPort = I2S_NUM_0;
constexpr uint32_t kRate = 44100;
constexpr size_t kFrames = 256;
constexpr uint32_t kToneMs = 500;
constexpr uint32_t kToneIntervalMs = 5000;
constexpr float kTau = 6.28318530718f;
constexpr uint8_t kM5IoeG3AudioPower = 2;
constexpr uint8_t kM5IoeG10SpeakerPa = 9;

int16_t rx_pcm[kFrames * 2];
int16_t tx_pcm[kFrames * 2];
std::atomic<bool> running{false};
std::atomic<bool> capture_enabled{false};
std::atomic<uint32_t> tone_start_at_ms{0};
std::atomic<uint32_t> tone_until_ms{0};
std::atomic<uint32_t> capture_rms{0};
std::atomic<uint32_t> capture_count{0};
TaskHandle_t rx_task_handle = nullptr;
TaskHandle_t tx_task_handle = nullptr;
bool codec_ready = false;

bool write_codec(uint8_t reg, uint8_t value) {
  return M5.In_I2C.writeRegister8(0x18, reg, value, 100000);
}

bool init_codec_both() {
  auto& ioe = M5.getIOExpander(0);
  ioe.digitalWrite(kM5IoeG3AudioPower, true);
  delay(8);

  // These are the board-library's ES8311 ADC and DAC settings merged into
  // one codec reset/configuration. Clock-enable bits 0..3 are ORed so both
  // ADC and DAC remain live; the common 44.1 kHz bus uses BCLK*8 = MCLK.
  const uint8_t regs[][2] = {
      {0x00, 0x80}, {0x01, 0xBF}, {0x02, 0x18}, {0x0D, 0x01},
      {0x0E, 0x02}, {0x12, 0x00}, {0x13, 0x10}, {0x14, 0x17},
      {0x17, 0xCB}, {0x1C, 0x64}, {0x32, 0xCB}, {0x37, 0x08},
  };
  for (const auto& pair : regs) {
    if (!write_codec(pair[0], pair[1])) return false;
    delay(1);
  }
  // ES8311 capture needs SYSTEM(0x0D) asserted after the I2S clock starts.
  return write_codec(0x0D, 0x01);
}

bool init_i2s_duplex() {
  i2s_config_t config = {};
  config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
  config.sample_rate = kRate;
  config.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  config.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL2 | ESP_INTR_FLAG_IRAM;
  config.dma_buf_count = 4;
  config.dma_buf_len = kFrames;
  config.use_apll = true;
  config.tx_desc_auto_clear = true;
  if (i2s_driver_install(kPort, &config, 0, nullptr) != ESP_OK) return false;

  i2s_pin_config_t pins = {};
  pins.mck_io_num = GPIO_NUM_18;
  pins.bck_io_num = GPIO_NUM_17;
  pins.ws_io_num = GPIO_NUM_15;
  pins.data_out_num = GPIO_NUM_21;
  pins.data_in_num = GPIO_NUM_16;
  if (i2s_set_pin(kPort, &pins) != ESP_OK) {
    i2s_driver_uninstall(kPort);
    return false;
  }
  if (i2s_start(kPort) != ESP_OK) {
    i2s_driver_uninstall(kPort);
    return false;
  }
  if (!init_codec_both()) {
    i2s_stop(kPort);
    i2s_driver_uninstall(kPort);
    return false;
  }
  M5.getIOExpander(0).digitalWrite(kM5IoeG10SpeakerPa, true);
  return true;
}

void rx_task(void*) {
  while (running.load(std::memory_order_acquire)) {
    size_t bytes = 0;
    const esp_err_t result = i2s_read(kPort, rx_pcm, sizeof(rx_pcm), &bytes, pdMS_TO_TICKS(100));
    if (result != ESP_OK || bytes < sizeof(int16_t) * 2) continue;
    if (!capture_enabled.load(std::memory_order_acquire)) continue;
    const size_t samples = bytes / sizeof(int16_t);
    uint64_t sum = 0;
    for (size_t i = 0; i < samples; ++i) {
      const int32_t s = rx_pcm[i];
      sum += static_cast<uint64_t>(s * s);
    }
    capture_rms.store(static_cast<uint32_t>(sqrt(static_cast<double>(sum / samples))),
                      std::memory_order_release);
    capture_count.fetch_add(1, std::memory_order_relaxed);
  }
  vTaskDelete(nullptr);
}

void tx_task(void*) {
  uint32_t phase = 0;
  while (running.load(std::memory_order_acquire)) {
    const uint32_t now = millis();
    const uint32_t tone_start = tone_start_at_ms.load(std::memory_order_acquire);
    const uint32_t tone_end = tone_until_ms.load(std::memory_order_acquire);
    const bool tone = tone_start != 0 &&
        static_cast<int32_t>(now - tone_start) >= 0 &&
        static_cast<int32_t>(tone_end - now) > 0;
    for (size_t frame = 0; frame < kFrames; ++frame) {
      int16_t sample = 0;
      if (tone) {
        // 320-count amplitude keeps this board/PA probe intentionally quiet.
        const float angle = kTau * 660.0f * static_cast<float>(phase++) / kRate;
        sample = static_cast<int16_t>(320.0f * sinf(angle));
      }
      tx_pcm[frame * 2] = sample;
      tx_pcm[frame * 2 + 1] = sample;
    }
    size_t written = 0;
    if (i2s_write(kPort, tx_pcm, sizeof(tx_pcm), &written, pdMS_TO_TICKS(100)) != ESP_OK) {
      vTaskDelay(1);
    }
  }
  vTaskDelete(nullptr);
}

void start_probe() {
  if (!codec_ready) {
    M5.Display.fillScreen(TFT_BLACK);
    M5.Display.drawCenterString("双工音频初始化失败", M5.Display.width() / 2, M5.Display.height() / 2);
    Serial.println("DUPLEX_PROBE_INIT failed=codec_or_i2s");
    return;
  }
  capture_enabled.store(true, std::memory_order_release);
  capture_count.store(0);
  Serial.println("DUPLEX_PROBE capture=on tx=continuous_zero tone=press_B");
}

void stop_probe() {
  if (!capture_enabled.exchange(false, std::memory_order_acq_rel)) return;
  Serial.printf("DUPLEX_PROBE capture=off blocks=%lu rms=%lu\n",
                static_cast<unsigned long>(capture_count.load()),
                static_cast<unsigned long>(capture_rms.load()));
}
}  // namespace

void setup() {
  auto cfg = M5.config();
  cfg.fallback_board = m5::board_t::board_M5StopWatch;
  M5.begin(cfg);
  Serial.begin(115200);
  M5.Display.setRotation(0);
  codec_ready = init_i2s_duplex();
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.drawCenterString(codec_ready ? "双工探针：短按 A 开始" : "双工探针初始化失败",
                              M5.Display.width() / 2, M5.Display.height() / 2 - 20);
  M5.Display.drawCenterString("录音持续时短按 B 播放提示音", M5.Display.width() / 2,
                              M5.Display.height() / 2 + 20);
  Serial.printf("DUPLEX_PROBE_INIT i2s=%u codec=%u mac=hardware\n",
                codec_ready ? 1 : 0, codec_ready ? 1 : 0);
  if (codec_ready) {
    running.store(true, std::memory_order_release);
    xTaskCreatePinnedToCore(rx_task, "duplex_rx", 4096, nullptr, 20, &rx_task_handle, 1);
    xTaskCreatePinnedToCore(tx_task, "duplex_tx", 4096, nullptr, 20, &tx_task_handle, 1);
    capture_count.store(0);
    capture_enabled.store(true, std::memory_order_release);
    const uint32_t tone_start = millis() + 1500;
    tone_start_at_ms.store(tone_start, std::memory_order_release);
    tone_until_ms.store(tone_start + kToneMs, std::memory_order_release);
    Serial.printf("DUPLEX_PROBE auto_capture=on tone_period_ms=%lu tone_ms=%lu\n",
                  static_cast<unsigned long>(kToneIntervalMs),
                  static_cast<unsigned long>(kToneMs));
  }
}

void loop() {
  M5.update();
  if (M5.BtnA.wasPressed()) {
    if (running.load(std::memory_order_acquire)) stop_probe();
    else start_probe();
  }
  if (M5.BtnB.wasPressed() && capture_enabled.load(std::memory_order_acquire)) {
    const uint32_t tone_start = millis();
    tone_start_at_ms.store(tone_start, std::memory_order_release);
    tone_until_ms.store(tone_start + kToneMs, std::memory_order_release);
    Serial.printf("DUPLEX_PROBE tone=on capture_rms=%lu\n",
                  static_cast<unsigned long>(capture_rms.load()));
  }
  static uint32_t next_tone_schedule = 0;
  if (capture_enabled.load(std::memory_order_acquire) &&
      static_cast<int32_t>(millis() - next_tone_schedule) >= 0) {
    const uint32_t tone_start = millis();
    tone_start_at_ms.store(tone_start, std::memory_order_release);
    tone_until_ms.store(tone_start + kToneMs, std::memory_order_release);
    next_tone_schedule = tone_start + kToneIntervalMs;
    Serial.printf("DUPLEX_PROBE tone_window start_ms=%lu rms_before=%lu\n",
                  static_cast<unsigned long>(tone_start),
                  static_cast<unsigned long>(capture_rms.load()));
  }
  static uint32_t next_draw = 0;
  static uint32_t next_log = 0;
  if (capture_enabled.load(std::memory_order_acquire) && millis() >= next_draw) {
    next_draw = millis() + 200;
    M5.Display.fillRect(0, M5.Display.height() / 2 + 58, M5.Display.width(), 70, TFT_BLACK);
    char status[48];
    snprintf(status, sizeof(status), "采集中  RMS %lu",
             static_cast<unsigned long>(capture_rms.load()));
    M5.Display.drawCenterString(status, M5.Display.width() / 2, M5.Display.height() / 2 + 72);
  }
  if (capture_enabled.load(std::memory_order_acquire) && millis() >= next_log) {
    next_log = millis() + 500;
    Serial.printf("DUPLEX_PROBE_RMS samples=%lu level=%lu\n",
                  static_cast<unsigned long>(capture_count.load()),
                  static_cast<unsigned long>(capture_rms.load()));
  }
  delay(1);
}
