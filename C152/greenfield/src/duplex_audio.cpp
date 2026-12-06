#include "duplex_audio.h"
#include "devlog.h"

#include <M5Unified.h>
#include <Arduino.h>
#include <driver/i2s_std.h>
#include <esp_aec.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "bridge_client.h"

namespace {
constexpr i2s_port_t kI2sPort = I2S_NUM_0;
constexpr uint32_t kSampleRate = 16000;
constexpr gpio_num_t kMclk = GPIO_NUM_18;
constexpr gpio_num_t kBclk = GPIO_NUM_17;
constexpr gpio_num_t kWs = GPIO_NUM_15;
constexpr gpio_num_t kDout = GPIO_NUM_21;
constexpr gpio_num_t kDin = GPIO_NUM_16;
constexpr uint8_t kIoeAudioPower = 2;  // M5IOE1 G3
constexpr uint8_t kIoeSpeakerPa = 9;   // M5IOE1 G10
constexpr size_t kAmbientSamples = 1600;
constexpr size_t kTtsSamples = 640;
constexpr size_t kMaxAecSamples = 1024;
// Keep the audio worker real-time; the UI/network loop must never block on USB
// diagnostics, so serial logging is non-blocking when no monitor is attached.
constexpr UBaseType_t kAudioTaskPriority = 20;

i2s_chan_handle_t tx_channel = nullptr;
i2s_chan_handle_t rx_channel = nullptr;
aec_handle_t* aec = nullptr;
int16_t* aec_mic = nullptr;
int16_t* aec_ref = nullptr;
int16_t* aec_out = nullptr;
int16_t rx_stereo[kMaxAecSamples * 2];
int16_t tx_stereo[kMaxAecSamples * 2];
int16_t playback_ref[kMaxAecSamples] = {};
int16_t tts_frame[kTtsSamples];
int16_t ambient_mailbox[kAmbientSamples];
int16_t ambient_current[kAmbientSamples];
size_t aec_frame_samples = 0;
std::atomic<bool> initialized{false};
std::atomic<bool> microphone_enabled{false};
std::atomic<bool> audio_task_running{false};
std::atomic<bool> ambient_pending{false};
std::atomic<bool> playback_active{false};
std::atomic<uint8_t> volume_step{10};
// UI-only level meters (0..255), written by the audio task, read by the face.
std::atomic<uint8_t> ui_mic_level{0};
std::atomic<uint8_t> ui_play_level{0};
std::atomic<uint32_t> probe_remaining_samples{0};
std::atomic<uint32_t> probe_sample_count{0};
std::atomic<uint32_t> probe_peak{0};
std::atomic<uint32_t> probe_rms{0};
std::atomic<bool> probe_started{false};
uint64_t probe_energy = 0;  // protected by probe_mux
std::atomic<uint32_t> diagnostic_tone_remaining{0};
std::atomic<uint32_t> diagnostic_tone_written{0};
uint32_t diagnostic_tone_phase = 0;  // audio task only
portMUX_TYPE probe_mux = portMUX_INITIALIZER_UNLOCKED;
// Playback level per TTS turn, measured on the samples actually written to I2S
// (after volume gain). Written/read only by the audio task.
int32_t turn_peak = 0;
uint64_t turn_sq_sum = 0;
uint32_t turn_samples = 0;
portMUX_TYPE ambient_mux = portMUX_INITIALIZER_UNLOCKED;

bool write_codec(uint8_t reg, uint8_t value) {
  return M5.In_I2C.writeRegister8(0x18, reg, value, 100000);
}

bool configure_es8311_both() {
  auto& ioe = M5.getIOExpander(0);
  ioe.digitalWrite(kIoeAudioPower, true);
  delay(8);

  // Clocking follows the C152/StopWatch 16 kHz voice configuration. ADC and
  // DAC setup are merged so neither direction resets the other's power state.
  const uint8_t regs[][2] = {
      // REG01 clock enables (MCLK from BCLK): the stock M5Unified speaker init writes
      // 0xB5 (DAC clocks: bits 2,0) and the stock mic init writes 0xBA (ADC clocks:
      // bits 3,1). Duplex needs both, so 0xBF. 0xBA alone leaves the DAC clock off
      // and the speaker silent although I2S TX/PA are running.
      {0x00, 0x80}, {0x01, 0xBF}, {0x02, 0x18}, {0x0D, 0x01},
      {0x0E, 0x02}, {0x12, 0x00}, {0x13, 0x10}, {0x14, 0x17},
      {0x17, 0xCB}, {0x1C, 0x64}, {0x32, 0xCB}, {0x37, 0x08},
  };
  for (const auto& pair : regs) {
    if (!write_codec(pair[0], pair[1])) return false;
    delay(1);
  }
  if (!write_codec(0x0D, 0x01)) return false;
  ioe.digitalWrite(kIoeSpeakerPa, true);
  // Read back the playback-critical registers so a silent speaker can be told
  // apart from a bus/codec problem from the device log alone.
  DEVLOG("CODEC_REGS r01=%02X r0D=%02X r12=%02X r13=%02X r32=%02X r37=%02X",
         M5.In_I2C.readRegister8(0x18, 0x01, 100000), M5.In_I2C.readRegister8(0x18, 0x0D, 100000),
         M5.In_I2C.readRegister8(0x18, 0x12, 100000), M5.In_I2C.readRegister8(0x18, 0x13, 100000),
         M5.In_I2C.readRegister8(0x18, 0x32, 100000), M5.In_I2C.readRegister8(0x18, 0x37, 100000));
  return true;
}

bool configure_i2s_both() {
  i2s_chan_config_t channel_cfg = I2S_CHANNEL_DEFAULT_CONFIG(kI2sPort, I2S_ROLE_MASTER);
  channel_cfg.dma_desc_num = 4;
  // Half-sized DMA descriptors reduce internal-RAM pressure and output queue
  // latency; the driver still assembles complete 512-sample AEC frames.
  channel_cfg.dma_frame_num = 256;
  channel_cfg.auto_clear = true;
  if (i2s_new_channel(&channel_cfg, &tx_channel, &rx_channel) != ESP_OK) return false;

  i2s_std_config_t std_cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSampleRate),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
          I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {
          .mclk = kMclk,
          .bclk = kBclk,
          .ws = kWs,
          .dout = kDout,
          .din = kDin,
          .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
      },
  };
  if (i2s_channel_init_std_mode(tx_channel, &std_cfg) != ESP_OK ||
      i2s_channel_init_std_mode(rx_channel, &std_cfg) != ESP_OK) return false;
  if (i2s_channel_enable(tx_channel) != ESP_OK ||
      i2s_channel_enable(rx_channel) != ESP_OK) return false;
  return true;
}

bool create_aec() {
  aec_config_t config = {};
  config.mic_num = 1;
  config.ref_num = 1;
  config.out_num = 1;
  config.filter_length = 4;
  config.sample_rate = kSampleRate;
  config.caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  config.mode = AEC_MODE_FD_LOW_COST;
  config.nlp_level = AEC_NLP_LEVEL_NORMAL;
  aec = aec_create_from_config(&config);
  if (aec == nullptr) return false;
  const int frame_size = aec_get_chunksize(aec);
  if (frame_size <= 0 || static_cast<size_t>(frame_size) > kMaxAecSamples) return false;
  aec_frame_samples = static_cast<size_t>(frame_size);
  const size_t bytes = aec_frame_samples * sizeof(int16_t);
  aec_mic = static_cast<int16_t*>(heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT));
  aec_ref = static_cast<int16_t*>(heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT));
  aec_out = static_cast<int16_t*>(heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT));
  return aec_mic != nullptr && aec_ref != nullptr && aec_out != nullptr;
}

void copy_output(int16_t* destination, size_t count, size_t& tts_offset,
                 bool& tts_loaded, size_t& ambient_offset) {
  size_t written = 0;
  const bool tts_active = Bridge.ttsActive() || Bridge.ttsPending();
  if (tts_active) {
    ambient_offset = kAmbientSamples;
    ambient_pending.store(false, std::memory_order_release);
    while (written < count) {
      if (!tts_loaded || tts_offset >= kTtsSamples) {
        if (!Bridge.takeTtsFrame(tts_frame, kTtsSamples)) break;
        tts_loaded = true;
        tts_offset = 0;
      }
      const size_t take = std::min(count - written, kTtsSamples - tts_offset);
      memcpy(destination + written, tts_frame + tts_offset, take * sizeof(int16_t));
      written += take;
      tts_offset += take;
      if (tts_offset == kTtsSamples) tts_loaded = false;
    }
  } else {
    tts_loaded = false;
    tts_offset = 0;
    if (ambient_offset >= kAmbientSamples && ambient_pending.exchange(false)) {
      portENTER_CRITICAL(&ambient_mux);
      memcpy(ambient_current, ambient_mailbox, sizeof(ambient_current));
      portEXIT_CRITICAL(&ambient_mux);
      ambient_offset = 0;
    }
    if (ambient_offset < kAmbientSamples) {
      const size_t take = std::min(count, kAmbientSamples - ambient_offset);
      memcpy(destination, ambient_current + ambient_offset, take * sizeof(int16_t));
      ambient_offset += take;
      written += take;
    }
    if (written == 0 && ambient_offset >= kAmbientSamples) {
      const uint32_t requested = diagnostic_tone_remaining.load(std::memory_order_acquire);
      const size_t take = std::min<size_t>(count, requested);
      if (take > 0) {
        constexpr uint32_t kPhaseStep = static_cast<uint32_t>(
            (440.0 * 4294967296.0) / static_cast<double>(kSampleRate));
        for (size_t i = 0; i < take; ++i) {
          const float phase = static_cast<float>(diagnostic_tone_phase) *
                              (6.28318530718f / 4294967296.0f);
          destination[i] = static_cast<int16_t>(sinf(phase) * 1200.0f);
          diagnostic_tone_phase += kPhaseStep;
        }
        diagnostic_tone_remaining.fetch_sub(static_cast<uint32_t>(take), std::memory_order_acq_rel);
        diagnostic_tone_written.fetch_add(static_cast<uint32_t>(take), std::memory_order_relaxed);
        written += take;
      }
    }
  }

  if (written < count) memset(destination + written, 0, (count - written) * sizeof(int16_t));
  const bool audible = written > 0 && tts_active;
  playback_active.store(audible || (written > 0 && ambient_offset < kAmbientSamples),
                        std::memory_order_release);

  const float gain = static_cast<float>(volume_step.load(std::memory_order_relaxed)) / 10.0f;
  for (size_t i = 0; i < count; ++i) {
    const int32_t scaled = static_cast<int32_t>(destination[i] * gain);
    destination[i] = static_cast<int16_t>(std::clamp<int32_t>(scaled, -32768, 32767));
  }
  if (tts_active) {
    int32_t frame_peak = 0;
    for (size_t i = 0; i < count; ++i) {
      const int32_t v = destination[i];
      const int32_t a = v < 0 ? -v : v;
      if (a > turn_peak) turn_peak = a;
      if (a > frame_peak) frame_peak = a;
      turn_sq_sum += static_cast<uint64_t>(static_cast<int64_t>(v) * v);
    }
    turn_samples += static_cast<uint32_t>(count);
    ui_play_level.store(static_cast<uint8_t>(std::min<int32_t>(255, frame_peak / 96)), std::memory_order_relaxed);
  } else {
    ui_play_level.store(0, std::memory_order_relaxed);
  }
}
}  // namespace

C152DuplexAudio DuplexAudio;

bool C152DuplexAudio::begin() {
  if (initialized.load()) return true;
  if (!configure_i2s_both()) {
    devlog_line("DUPLEX_AUDIO_INIT failed=i2s_channels");
    return false;
  }
  if (!configure_es8311_both()) {
    devlog_line("DUPLEX_AUDIO_INIT failed=es8311_both");
    return false;
  }
  if (!create_aec()) {
    devlog_line("DUPLEX_AUDIO_INIT failed=fd_aec");
    return false;
  }
  audio_task_running.store(true, std::memory_order_release);
  if (xTaskCreatePinnedToCore(taskEntry, "c152_duplex_audio", 8192, this,
                              kAudioTaskPriority, nullptr, 1) != pdPASS) {
    audio_task_running.store(false, std::memory_order_release);
    devlog_line("DUPLEX_AUDIO_INIT failed=audio_task");
    return false;
  }
  initialized.store(true, std::memory_order_release);
  DEVLOG("DUPLEX_AUDIO_INIT i2s_tx_rx=1 rate=%lu aec=fd_low_cost frame=%u\n",
                static_cast<unsigned long>(kSampleRate), static_cast<unsigned>(aec_frame_samples));
  return true;
}

bool C152DuplexAudio::ready() const { return initialized.load(std::memory_order_acquire); }

void C152DuplexAudio::setMicrophoneEnabled(bool enabled) {
  microphone_enabled.store(enabled, std::memory_order_release);
  if (enabled) clearAmbient();
}

bool C152DuplexAudio::microphoneEnabled() const {
  return microphone_enabled.load(std::memory_order_acquire);
}

void C152DuplexAudio::setVolumeStep(uint8_t step) {
  volume_step.store(std::min<uint8_t>(step, 10), std::memory_order_release);
}

bool C152DuplexAudio::playbackActive() const {
  return playback_active.load(std::memory_order_acquire);
}

bool C152DuplexAudio::startDiagnosticMicProbe(uint16_t duration_ms) {
  if (!ready() || microphoneEnabled() || duration_ms == 0 || duration_ms > 1000) return false;
  portENTER_CRITICAL(&probe_mux);
  probe_sample_count.store(0, std::memory_order_relaxed);
  probe_peak.store(0, std::memory_order_relaxed);
  probe_rms.store(0, std::memory_order_relaxed);
  probe_energy = 0;
  probe_started.store(true, std::memory_order_release);
  probe_remaining_samples.store(kSampleRate * duration_ms / 1000, std::memory_order_release);
  portEXIT_CRITICAL(&probe_mux);
  return true;
}

bool C152DuplexAudio::diagnosticMicProbeDone() const {
  return probe_started.load(std::memory_order_acquire) &&
         probe_remaining_samples.load(std::memory_order_acquire) == 0;
}

void C152DuplexAudio::diagnosticMicProbeResult(uint32_t& samples, uint32_t& rms,
                                               uint32_t& peak) const {
  portENTER_CRITICAL(&probe_mux);
  samples = probe_sample_count.load(std::memory_order_relaxed);
  rms = probe_rms.load(std::memory_order_relaxed);
  peak = probe_peak.load(std::memory_order_relaxed);
  portEXIT_CRITICAL(&probe_mux);
}

bool C152DuplexAudio::startDiagnosticTone(uint16_t duration_ms) {
  if (!ready() || microphoneEnabled() || playbackActive() || duration_ms == 0 || duration_ms > 250 ||
      Bridge.ttsActive() || Bridge.ttsPending()) return false;
  diagnostic_tone_written.store(0, std::memory_order_relaxed);
  diagnostic_tone_remaining.store(kSampleRate * duration_ms / 1000, std::memory_order_release);
  return true;
}

bool C152DuplexAudio::diagnosticToneDone() const {
  return diagnostic_tone_remaining.load(std::memory_order_acquire) == 0;
}

uint32_t C152DuplexAudio::diagnosticToneSamples() const {
  return diagnostic_tone_written.load(std::memory_order_acquire);
}

void C152DuplexAudio::submitAmbient(const int16_t* pcm, size_t samples) {
  if (pcm == nullptr || samples == 0 || microphoneEnabled() ||
      Bridge.ttsActive() || Bridge.ttsPending()) return;
  const size_t copy_count = std::min(samples, kAmbientSamples);
  portENTER_CRITICAL(&ambient_mux);
  memcpy(ambient_mailbox, pcm, copy_count * sizeof(int16_t));
  if (copy_count < kAmbientSamples) {
    memset(ambient_mailbox + copy_count, 0,
           (kAmbientSamples - copy_count) * sizeof(int16_t));
  }
  portEXIT_CRITICAL(&ambient_mux);
  ambient_pending.store(true, std::memory_order_release);
}

void C152DuplexAudio::clearAmbient() {
  ambient_pending.store(false, std::memory_order_release);
}

void C152DuplexAudio::taskEntry(void* argument) {
  static_cast<C152DuplexAudio*>(argument)->audioTask();
}

void C152DuplexAudio::audioTask() {
  size_t tts_offset = 0;
  size_t ambient_offset = kAmbientSamples;
  bool tts_loaded = false;
  const size_t stereo_bytes = aec_frame_samples * 2 * sizeof(int16_t);
  while (audio_task_running.load(std::memory_order_acquire)) {
    size_t bytes_read = 0;
    const esp_err_t read_result = i2s_channel_read(
        rx_channel, rx_stereo, stereo_bytes, &bytes_read, 100);
    if (read_result != ESP_OK || bytes_read != stereo_bytes) continue;

    // Keep the duplex I2S clock running so playback remains gap-free, but do
    // not downmix microphone samples or run AEC while the user has muted the
    // microphone. The previous unconditional AEC call consumed CPU on every
    // 32 ms frame even during ordinary idle/response playback.
    const bool mic_for_frame = microphone_enabled.load(std::memory_order_acquire);
    if (mic_for_frame) {
      // ES8311 is configured as a mono ADC on a two-slot I2S bus. Averaging
      // the slots also tolerates board revisions that mirror mono into both.
      for (size_t i = 0; i < aec_frame_samples; ++i) {
        const int32_t left = rx_stereo[i * 2];
        const int32_t right = rx_stereo[i * 2 + 1];
        aec_mic[i] = static_cast<int16_t>((left + right) / 2);
      }
      memcpy(aec_ref, playback_ref, aec_frame_samples * sizeof(int16_t));
      aec_process(aec, aec_mic, aec_ref, aec_out);
      uint32_t sum = 0;
      for (size_t i = 0; i < aec_frame_samples; ++i) {
        const int32_t v = aec_out[i];
        sum += static_cast<uint32_t>(v < 0 ? -v : v);
      }
      const uint32_t mean = aec_frame_samples ? sum / aec_frame_samples : 0;
      ui_mic_level.store(static_cast<uint8_t>(std::min<uint32_t>(255, mean / 10)), std::memory_order_relaxed);
    } else {
      const uint32_t remaining = probe_remaining_samples.load(std::memory_order_acquire);
      if (remaining > 0 && !microphone_enabled.load(std::memory_order_acquire)) {
        const size_t take = std::min<size_t>(aec_frame_samples, remaining);
        uint64_t sum_squares = 0;
        uint32_t peak = 0;
        for (size_t i = 0; i < take; ++i) {
          const int32_t sample = (static_cast<int32_t>(rx_stereo[i * 2]) +
                                  static_cast<int32_t>(rx_stereo[i * 2 + 1])) / 2;
          const uint32_t magnitude = static_cast<uint32_t>(sample < 0 ? -sample : sample);
          sum_squares += static_cast<uint64_t>(magnitude) * magnitude;
          peak = std::max(peak, magnitude);
        }
        portENTER_CRITICAL(&probe_mux);
        const uint32_t prior_samples = probe_sample_count.load(std::memory_order_relaxed);
        // RMS is accumulated in bounded chunks to avoid retaining or exporting PCM.
        probe_energy += sum_squares;
        const uint32_t total_samples = prior_samples + static_cast<uint32_t>(take);
        probe_sample_count.store(total_samples, std::memory_order_relaxed);
        probe_peak.store(std::max(probe_peak.load(std::memory_order_relaxed), peak), std::memory_order_relaxed);
        probe_rms.store(total_samples ? static_cast<uint32_t>(sqrt(static_cast<double>(probe_energy) /
                                      static_cast<double>(total_samples))) : 0, std::memory_order_relaxed);
        portEXIT_CRITICAL(&probe_mux);
        probe_remaining_samples.fetch_sub(static_cast<uint32_t>(take), std::memory_order_acq_rel);
      }
      ui_mic_level.store(0, std::memory_order_relaxed);
    }
    // Recheck the live switch before enqueueing so a mute that arrived during
    // AEC processing cannot leak one more captured frame to the bridge.
    if (mic_for_frame && microphone_enabled.load(std::memory_order_acquire) &&
        Bridge.continuousListening()) {
      Bridge.pushPcm(aec_out, aec_frame_samples);
    }

    copy_output(tx_stereo, aec_frame_samples, tts_offset, tts_loaded, ambient_offset);
    {
      static bool was_tts = false;
      const bool now_tts = Bridge.ttsActive() || Bridge.ttsPending();
      if (was_tts && !now_tts && turn_samples > 0) {
        const uint32_t rms = static_cast<uint32_t>(
            std::sqrt(static_cast<double>(turn_sq_sum) / static_cast<double>(turn_samples)));
        DEVLOG("PLAY_PEAK peak=%ld rms=%lu ms=%lu vol=%u",
               static_cast<long>(turn_peak), static_cast<unsigned long>(rms),
               static_cast<unsigned long>(turn_samples / (kSampleRate / 1000)),
               static_cast<unsigned>(volume_step.load(std::memory_order_relaxed)));
        turn_peak = 0; turn_sq_sum = 0; turn_samples = 0;
      }
      was_tts = now_tts;
    }
    // Expand mono -> stereo IN PLACE. Must run from the end: a forward loop
    // overwrites tx_stereo[i] (i>=1) before it is read, so every sample became
    // the frame's first sample (32 ms sample-and-hold buzz = "electronic noise").
    for (size_t i = aec_frame_samples; i-- > 0;) {
      const int16_t sample = tx_stereo[i];
      playback_ref[i] = sample;
      tx_stereo[i * 2] = sample;
      tx_stereo[i * 2 + 1] = sample;
    }
    size_t bytes_written = 0;
    const esp_err_t write_result = i2s_channel_write(
        tx_channel, tx_stereo, stereo_bytes, &bytes_written, 100);
    if (write_result != ESP_OK || bytes_written != stereo_bytes) {
      DEVLOG("DUPLEX_AUDIO_IO write_error=%s bytes=%u\n",
                    esp_err_to_name(write_result), static_cast<unsigned>(bytes_written));
    }
  }
  vTaskDelete(nullptr);
}

uint8_t C152DuplexAudio::micLevel() const { return ui_mic_level.load(std::memory_order_relaxed); }
uint8_t C152DuplexAudio::playbackLevel() const { return ui_play_level.load(std::memory_order_relaxed); }
