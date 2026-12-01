#include <M5Unified.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>

namespace {
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kSamplesPerBlock = 1600;  // 100 ms, mono PCM16
constexpr size_t kBytesPerSecond = kSampleRate * sizeof(int16_t);
constexpr size_t kMinimumCaptureBytes = kBytesPerSecond * 180;  // 3 minutes minimum
constexpr size_t kCaptureReserveBytes = 512 * 1024;             // leave room for runtime/UI

enum class UiState : uint8_t { kReady, kWarming, kListening, kCaptured, kPlaying, kStopped, kError };

int16_t* capture = nullptr;
int16_t mic_blocks[2][kSamplesPerBlock];
std::atomic<size_t> captured_samples{0};
std::atomic<bool> capture_full{false};
size_t mic_block_index = 0;
size_t last_clip_samples = 0;
size_t capture_capacity_samples = 0;
size_t capture_capacity_bytes = 0;
uint32_t capture_started_ms = 0;
uint32_t mic_warmup_until_ms = 0;
std::atomic<UiState> state{UiState::kReady};
bool mic_started = false;
bool speaker_started = false;
bool touch_active = false;
int touch_x = 0;
int touch_y = 0;
char last_gesture[20] = "NONE";

const char* state_text() {
  switch (state) {
    case UiState::kReady: return "READY  Hold A to talk";
    case UiState::kWarming: return "MIC WARMING  Keep holding A";
    case UiState::kListening: return "LISTENING  Release A to send";
    case UiState::kCaptured: return "CAPTURED  B plays local monitor";
    case UiState::kPlaying: return "PLAYING  B stops";
    case UiState::kStopped: return "STOPPED  Hold A to retry";
    case UiState::kError: return "MIC / MEMORY ERROR";
  }
  return "ERROR";
}

void draw_ui() {
  const int width = M5.Display.width();
  const int height = M5.Display.height();
  M5.Display.startWrite();
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextSize(2);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.drawCenterString("HERMES  /  C152", width / 2, 48);
  M5.Display.drawFastHLine(36, 102, width - 72, TFT_DARKGREY);
  M5.Display.setTextColor(state == UiState::kListening ? TFT_CYAN : TFT_WHITE, TFT_BLACK);
  M5.Display.drawCenterString(state_text(), width / 2, 128);
  M5.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  char line[64];
  const size_t samples = captured_samples.load(std::memory_order_acquire);
  snprintf(line, sizeof(line), "16 kHz PCM %u / %u sec",
           static_cast<unsigned>(samples / kSampleRate),
           static_cast<unsigned>(capture_capacity_samples / kSampleRate));
  M5.Display.drawCenterString(line, width / 2, 178);
  if (touch_active) {
    snprintf(line, sizeof(line), "TOUCH %03d,%03d  %s", touch_x, touch_y, last_gesture);
  } else {
    snprintf(line, sizeof(line), "A: RECORD     B: PLAY / STOP");
  }
  M5.Display.drawCenterString(line, width / 2, height - 64);
  M5.Display.drawCenterString("MIC IS ACTIVE ONLY WHILE A IS HELD", width / 2, height - 32);
  M5.Display.endWrite();
}

// Runs on M5Unified's capture task. Copy each released block into bounded
// PSRAM; never draw, allocate, or block in this callback.
void on_mic_block(void*, void* data, size_t length) {
  if (state != UiState::kListening || capture == nullptr || millis() < mic_warmup_until_ms) return;
  size_t old = captured_samples.load(std::memory_order_relaxed);
  const size_t count = length < kSamplesPerBlock ? length : kSamplesPerBlock;
  if (old >= capture_capacity_samples || count > capture_capacity_samples - old) {
    capture_full.store(true, std::memory_order_release);
    return;
  }
  memcpy(capture + old, data, count * sizeof(int16_t));
  captured_samples.store(old + count, std::memory_order_release);
  if (old + count >= capture_capacity_samples) capture_full.store(true, std::memory_order_release);
}

void begin_capture() {
  if (capture == nullptr) {
    state = UiState::kError;
    return;
  }
  const bool barge_in = speaker_started || state == UiState::kPlaying;
  if (barge_in) {
    M5.Speaker.stop();
    Serial.println("BARGE_IN source=button_A action=stop_playback_start_capture");
  }
  M5.Speaker.end();
  speaker_started = false;
  captured_samples.store(0, std::memory_order_release);
  capture_full.store(false, std::memory_order_release);
  mic_block_index = 0;
  state = UiState::kWarming;
  if (!M5.Mic.begin()) {
    state = UiState::kError;
    return;
  }
  mic_started = true;
  capture_started_ms = millis();
  mic_warmup_until_ms = capture_started_ms + 1000;
  Serial.println("PTT_START rate=16000 channels=1 format=pcm_s16le");
  draw_ui();
}

void end_capture() {
  if (!mic_started) return;
  state = UiState::kCaptured;
  M5.Mic.end();  // waits for the capture task to finish; pending requests may be dropped
  mic_started = false;
  last_clip_samples = captured_samples.load(std::memory_order_acquire);
  Serial.printf("PTT_STOP samples=%u bytes=%u duration_ms=%u\n",
                static_cast<unsigned>(last_clip_samples),
                static_cast<unsigned>(last_clip_samples * sizeof(int16_t)),
                static_cast<unsigned>(millis() - capture_started_ms));
  draw_ui();
}

void start_local_playback() {
  if (last_clip_samples == 0 || capture == nullptr) return;
  if (mic_started) end_capture();
  if (!M5.Speaker.begin()) {
    state = UiState::kError;
    draw_ui();
    return;
  }
  speaker_started = true;
  M5.Speaker.setVolume(180);
  if (!M5.Speaker.playRaw(capture, last_clip_samples, kSampleRate, false, 1, 0)) {
    M5.Speaker.end();
    speaker_started = false;
    state = UiState::kError;
    draw_ui();
    return;
  }
  state = UiState::kPlaying;
  Serial.printf("LOCAL_MONITOR_START samples=%u\n", static_cast<unsigned>(last_clip_samples));
  draw_ui();
}

void stop_playback() {
  M5.Speaker.stop();
  M5.Speaker.end();
  speaker_started = false;
  state = UiState::kStopped;
  Serial.println("PLAYBACK_STOP button=B");
  draw_ui();
}

void update_touch() {
  const auto count = M5.Touch.getCount();
  if (count > 0) {
    const auto point = M5.Touch.getDetail(0);
    touch_active = true;
    touch_x = point.x;
    touch_y = point.y;
  } else if (touch_active) {
    touch_active = false;
    snprintf(last_gesture, sizeof(last_gesture), "TAP/RELEASE");
  }
}
}  // namespace

void setup() {
  auto config = M5.config();
  M5.begin(config);
  Serial.begin(115200);
  M5.Display.setRotation(0);
  const size_t largest_psram_block = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (largest_psram_block > kCaptureReserveBytes) {
    capture_capacity_bytes = (largest_psram_block - kCaptureReserveBytes) & ~size_t(1);
  }
  if (capture_capacity_bytes >= kMinimumCaptureBytes) {
    capture = static_cast<int16_t*>(heap_caps_malloc(capture_capacity_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (capture != nullptr) capture_capacity_samples = capture_capacity_bytes / sizeof(int16_t);
  }
  if (capture == nullptr) state = UiState::kError;
  M5.Mic.setBufferReleaseCallback(nullptr, on_mic_block);
  Serial.printf("C152 PTT ready psram=%s largest_block=%u capture_bytes=%u max_seconds=%u min_seconds=%u\n",
                capture ? "ok" : "failed", static_cast<unsigned>(largest_psram_block),
                static_cast<unsigned>(capture_capacity_bytes),
                static_cast<unsigned>(capture_capacity_samples / kSampleRate),
                static_cast<unsigned>(kMinimumCaptureBytes / kBytesPerSecond));
  draw_ui();
}

void loop() {
  M5.update();
  update_touch();

  // A is the highest-priority user input: press immediately preempts playback.
  if (M5.BtnA.wasPressed()) begin_capture();
  if (state == UiState::kWarming && M5.BtnA.isPressed() && millis() >= mic_warmup_until_ms) {
    state = UiState::kListening;
    draw_ui();
  }
  if (M5.BtnA.isPressed() && (state == UiState::kListening || state == UiState::kWarming)) {
    // Back-pressure: record() returns false while both driver slots are busy.
    if (capture_full.load(std::memory_order_acquire)) {
      Serial.println("PTT_BUFFER_FULL stopping=psram_capacity_reached");
      end_capture();
    } else {
      const size_t index = mic_block_index;
      if (M5.Mic.record(mic_blocks[index], kSamplesPerBlock, kSampleRate, false)) {
        mic_block_index ^= 1;
      }
    }
  }
  if (M5.BtnA.wasReleased() && (state == UiState::kListening || state == UiState::kWarming)) end_capture();

  if (M5.BtnB.wasPressed()) {
    if (state == UiState::kPlaying) stop_playback();
    else if (state == UiState::kCaptured || state == UiState::kStopped) start_local_playback();
  }

  if (speaker_started && state == UiState::kPlaying && !M5.Speaker.isPlaying()) {
    M5.Speaker.end();
    speaker_started = false;
    state = UiState::kCaptured;
    Serial.println("LOCAL_MONITOR_DONE");
    draw_ui();
  }
  M5.delay(5);
}
