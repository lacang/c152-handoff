#include <M5Unified.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "bridge_client.h"
#include "devlog.h"
#include "interaction.h"
#include "animation_logic.h"
#include "duplex_audio.h"
#include <Preferences.h>
#include "face/face.h"
#include "ui/ui_kit.h"
#include <esp_system.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
extern const uint8_t icon_chat_start[] asm("_binary_assets_chat_png_start");
extern const uint8_t icon_chat_end[] asm("_binary_assets_chat_png_end");
extern const uint8_t icon_access_alarm_start[] asm("_binary_assets_access_alarm_png_start");
extern const uint8_t icon_access_alarm_end[] asm("_binary_assets_access_alarm_png_end");
extern const uint8_t icon_equalizer_start[] asm("_binary_assets_equalizer_png_start");
extern const uint8_t icon_equalizer_end[] asm("_binary_assets_equalizer_png_end");
extern const uint8_t icon_settings_start[] asm("_binary_assets_settings_png_start");
extern const uint8_t icon_settings_end[] asm("_binary_assets_settings_png_end");

namespace {
constexpr uint32_t kSampleRate = 16000;
// A full round-panel transfer is expensive on this ESP32. Keep the animation
// at 10 fps and never redraw while PCM capture owns the main loop.
constexpr uint32_t kAnimationFrameMs = 100;
constexpr size_t kSamplesPerBlock = 1600;  // 100 ms, mono PCM16
constexpr size_t kTtsFrameSamples = 640;  // 40 ms, mono PCM16
constexpr size_t kTtsBufferCount = 3;
constexpr uint32_t kTtsDrainMs = 160;

enum class UiState : uint8_t { kReady, kWarming, kListening, kPlaying, kStopped, kError };

int16_t mic_blocks[2][kSamplesPerBlock];
int16_t tts_frames[kTtsBufferCount][kTtsFrameSamples];
std::atomic<bool> tts_frame_busy[kTtsBufferCount] = {};
uint32_t capture_started_ms = 0;
uint32_t mic_warmup_until_ms = 0;
std::atomic<uint32_t> mic_record_requests{0};
std::atomic<uint32_t> mic_callback_blocks{0};
std::atomic<uint32_t> mic_captured_samples{0};
std::atomic<uint32_t> mic_first_callback_ms{0};
std::atomic<uint32_t> mic_last_callback_ms{0};
std::atomic<bool> mic_streaming{false};
uint32_t local_error_until_ms = 0;
char local_error_text[48] = "";
std::atomic<UiState> state{UiState::kReady};
bool mic_started = false;
bool listen_start_pending = false;
uint32_t listen_start_deadline_ms = 0;
bool speaker_started = false;
bool speaker_begin_failure_reported = false;
uint32_t tts_drain_started_ms = 0;
bool touch_active = false;
bool touch_released = false;
char last_bridge_status[48] = "";
char last_bridge_text[112] = "";
char last_chat_model[12] = "";
int touch_x = 0;
int touch_y = 0;
enum class Page { Voice, Apps, Stopwatch, Sound, Settings, Device };
Page page = Page::Voice;
Page previous_page = Page::Voice;
int touch_start_x = 0;
int touch_start_y = 0;
bool blue_long_capture = false;
bool stopwatch_a_pending = false;
bool stopwatch_b_pending = false;
bool stopwatch_a_hold_consumed = false;
bool stopwatch_b_hold_consumed = false;
bool stopwatch_button_a_down = false;
bool stopwatch_button_b_down = false;
M5Canvas character_canvas(&M5.Display);
// The UI is laid out on a fixed 480x480 design canvas. The canvas is centred on
// the panel the board reports (offset may be 0, negative or positive), so the
// face and every page work whatever M5GFX says the StopWatch panel size is.
constexpr int kCanvasW = 480;
constexpr int kCanvasH = 480;
int disp_ox = 0, disp_oy = 0;
bool canvas_ok = false;
// Survives a software/watchdog reset (not power-off): last uptime seen, so the
// next boot can say how long the previous run lasted.
RTC_NOINIT_ATTR uint32_t rtc_magic;
RTC_NOINIT_ATTR uint32_t rtc_last_up_s;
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
void push_canvas() { character_canvas.pushSprite(disp_ox, disp_oy); }
bool haptic_available = false;
bool last_bridge_error_notice_active = false;
QueueHandle_t haptic_queue = nullptr;
struct RemoteDiagnosticRun {
  bool active = false;
  uint8_t stage = 0;
  bool mic_probe_started = false;
  bool speaker_test_started = false;
  uint32_t started_ms = 0;
  uint32_t mic_samples = 0;
  uint32_t mic_rms = 0;
  uint32_t mic_peak = 0;
  bool haptic_commanded = false;
  C152DiagnosticRequest request{};
};
RemoteDiagnosticRun remote_diagnostic;

struct HapticRequest {
  uint8_t strength;
  uint16_t duration_ms;
};

template <typename Display>
void label_on(Display& display, const char* text, int x, int y, uint16_t color = TFT_WHITE) {
  display.setFont(&fonts::efontCN_24);
  display.setTextSize(1);
  display.setTextColor(color);
  display.drawCenterString(text, x, y);
}

template <typename Display>
void action(Display& display, const char* text, int x, int y, int width, uint16_t color) {
  display.fillRoundRect(x - width / 2, y - 8, width, 57, 24, color);
  label_on(display, text, x, y + 6);
}
bool stopwatch_running = false;
uint32_t stopwatch_started = 0;
uint32_t stopwatch_elapsed = 0;
uint32_t stopwatch_last_draw = 0;
uint32_t last_lap_at = 0;
uint32_t last_split = 0;
uint32_t lap_count = 0;
constexpr uint32_t kCountdownOptions[] = {0, 60000, 300000, 600000};
size_t countdown_option = 0;
bool countdown_finished = false;

enum class Soundscape : uint8_t { kOff, kWhiteNoise, kMeditation };
Soundscape soundscape = Soundscape::kOff;
constexpr uint16_t kBackground = 0x0843;
// Out-of-box 100%. At 80% testers still found replies quiet; PLAY_PEAK peaks
// at step 8 were <=19913 so step 10 stays under full scale. Slider can lower it.
uint8_t volume_step = 10;

uint8_t speaker_volume(bool ambient) {
  return volume_step * (ambient ? 12 : 24);
}

bool ambient_speaker = false;

// The user's volume choice survives reboots (NVS namespace "c152ui", key
// "vol", 0..10). Writes are debounced so dragging the ring wears flash once.
uint32_t volume_save_due_ms = 0;
void load_volume() {
  Preferences prefs;
  if (prefs.begin("c152ui", true)) {
    const uint8_t stored = prefs.getUChar("vol", volume_step);
    prefs.end();
    volume_step = stored > 10 ? 10 : stored;
  }
  DEVLOG("VOLUME_LOAD step=%u", static_cast<unsigned>(volume_step));
}
void save_volume_if_due() {
  if (!volume_save_due_ms || static_cast<int32_t>(millis() - volume_save_due_ms) < 0) return;
  volume_save_due_ms = 0;
  Preferences prefs;
  if (prefs.begin("c152ui", false)) {
    prefs.putUChar("vol", volume_step);
    prefs.end();
    DEVLOG("VOLUME_SAVED step=%u", static_cast<unsigned>(volume_step));
  }
}
void set_volume_step(int next) {
  next = next < 0 ? 0 : next > 10 ? 10 : next;
  if (next == volume_step) return;
  volume_step = static_cast<uint8_t>(next);
  DuplexAudio.setVolumeStep(volume_step);
  M5.Speaker.setVolume(speaker_volume(ambient_speaker));
  volume_save_due_ms = millis() + 1500;
  if (!volume_save_due_ms) volume_save_due_ms = 1;
}

void on_tts_buffer_released(void*, const void* data, uint8_t) {
  for (size_t i = 0; i < kTtsBufferCount; ++i) {
    if (data == tts_frames[i]) {
      tts_frame_busy[i].store(false, std::memory_order_release);
      return;
    }
  }
}

void reset_tts_buffers() {
  for (auto& busy : tts_frame_busy) busy.store(false, std::memory_order_release);
  tts_drain_started_ms = 0;
}

bool pulse_haptic(uint8_t strength, uint16_t duration_ms) {
  if (!haptic_available || haptic_queue == nullptr || strength == 0 || duration_ms == 0) return false;
  const HapticRequest request{strength, duration_ms};
  // Replace a stale queued cue rather than waiting behind it. All slow M5IOE1
  // I2C calls run on the dedicated worker, never on the UI/audio/network loop.
  return xQueueOverwrite(haptic_queue, &request) == pdPASS;
}

void haptic_worker(void*) {
  HapticRequest request{};
  for (;;) {
    if (xQueueReceive(haptic_queue, &request, portMAX_DELAY) != pdTRUE) continue;
    const uint32_t on_started_ms = millis();
    const bool started = M5.Power.setVibration(request.strength);
    const uint32_t on_call_ms = millis() - on_started_ms;
    DEVLOG("HAPTIC_ON ok=%u strength=%u call_ms=%lu duration_ms=%u",
           started ? 1 : 0, static_cast<unsigned>(request.strength),
           static_cast<unsigned long>(on_call_ms), static_cast<unsigned>(request.duration_ms));
    if (started) vTaskDelay(pdMS_TO_TICKS(request.duration_ms));
    // Always issue a stop, including when the start write failed partway. Keep
    // retrying in this worker if the expander is temporarily unavailable; a
    // failed stop must never silently become an unbounded vibration.
    bool stopped = false;
    uint32_t attempts = 0;
    uint32_t off_call_ms = 0;
    while (!stopped) {
      const uint32_t off_started_ms = millis();
      stopped = M5.Power.setVibration(0);
      off_call_ms += millis() - off_started_ms;
      ++attempts;
      if (!stopped) vTaskDelay(pdMS_TO_TICKS(25));
    }
    DEVLOG("HAPTIC_OFF ok=1 attempts=%lu call_ms=%lu",
           static_cast<unsigned long>(attempts), static_cast<unsigned long>(off_call_ms));
  }
}

constexpr size_t kAmbientSamples = 1600;
int16_t ambient_frame[kAmbientSamples];
uint32_t ambient_sample_position = 0;
uint32_t noise_state = 0xC1521234;

void stop_ambient_speaker() {
  if (DuplexAudio.ready()) {
    DuplexAudio.clearAmbient();
    ambient_speaker = false;
    return;
  }
  if (!ambient_speaker) return;
  M5.Speaker.stop();
  M5.Speaker.end();
  ambient_speaker = false;
}

void play_soundscape() {
  if (soundscape == Soundscape::kOff || mic_started || speaker_started ||
      Bridge.turnActive() || M5.BtnA.isPressed()) {
    stop_ambient_speaker();
    return;
  }
  if (DuplexAudio.ready()) {
    constexpr float kTau = 6.283185307f;
    for (size_t i = 0; i < kAmbientSamples; ++i) {
      if (soundscape == Soundscape::kWhiteNoise) {
        noise_state ^= noise_state << 13;
        noise_state ^= noise_state >> 17;
        noise_state ^= noise_state << 5;
        ambient_frame[i] = static_cast<int16_t>((static_cast<int32_t>(noise_state >> 16) - 32768) / 16);
      } else {
        const uint32_t sample = ambient_sample_position++ % (kSampleRate * 8);
        const float t = static_cast<float>(sample) / kSampleRate;
        const float swell = 0.45f - 0.25f * cosf(kTau * t / 8);
        ambient_frame[i] = static_cast<int16_t>(swell * (
            1500 * sinf(kTau * 110 * t) + 750 * sinf(kTau * 165 * t) +
            450 * sinf(kTau * 220 * t)));
      }
    }
    DuplexAudio.submitAmbient(ambient_frame, kAmbientSamples);
    ambient_speaker = true;
    return;
  }
  if (M5.Speaker.isPlaying()) return;
  if (!ambient_speaker) {
    if (!M5.Speaker.begin()) return;
    M5.Speaker.setVolume(speaker_volume(true));
    ambient_speaker = true;
  }
  constexpr float kTau = 6.283185307f;
  for (size_t i = 0; i < kAmbientSamples; ++i) {
    if (soundscape == Soundscape::kWhiteNoise) {
      noise_state ^= noise_state << 13;
      noise_state ^= noise_state >> 17;
      noise_state ^= noise_state << 5;
      ambient_frame[i] = static_cast<int16_t>((static_cast<int32_t>(noise_state >> 16) - 32768) / 16);
    } else {
      const uint32_t sample = ambient_sample_position++ % (kSampleRate * 8);
      const float t = static_cast<float>(sample) / kSampleRate;
      const float swell = 0.45f - 0.25f * cosf(kTau * t / 8);
      ambient_frame[i] = static_cast<int16_t>(swell * (
          1500 * sinf(kTau * 110 * t) + 750 * sinf(kTau * 165 * t) +
          450 * sinf(kTau * 220 * t)));
    }
  }
  M5.Speaker.playRaw(ambient_frame, kAmbientSamples, kSampleRate, false, 1, 0);
}

uint32_t stopwatch_time(uint32_t now) {
  return stopwatch_elapsed + (stopwatch_running ? now - stopwatch_started : 0);
}

// ---- face / overlays / settings state -----------------------------------
// Physical button positions: ui::kBtnADeg (KEY A, upper-left) and
// ui::kBtnBDeg (KEY B, upper-right). Used for the press ripple.
constexpr uint32_t kFaceFrameMs = 100;      // 10 fps idle: measured SDF cost dominates CPU
constexpr uint32_t kFaceAudioFrameMs = 100; // yield the main loop to the live audio uplink
constexpr uint32_t kFacePlaybackFrameMs = 67; // 15 fps while speaking; SDF cannot sustain 30 fps
constexpr uint32_t kFacePttFrameMs = 44;    // 22 fps, half-res, during PTT capture
constexpr uint32_t kSubAnimMs = 280;        // Brain <-> Volume slide
constexpr uint32_t kSwapAnimMs = 240;       // brain name sideways swap
constexpr uint32_t kRippleMs = 260;
constexpr uint32_t kSettingsAnimMs = 240;
constexpr uint32_t kSettingsFrameMs = 40;
constexpr const char* kUiBrainModels[ui::kBrainCount] = {"companion", "hermes", "feiyu", "codex"};

bool face_ready = false;
bool face_full_pending = true;
uint32_t last_face_frame_ms = 0;
ui::VoiceCompose voice_compose;
int observed_brain_index = -2;
int brain_toast_index = -1;
uint32_t brain_toast_until_ms = 0;
float ripple_deg = ui::kBtnADeg;
uint32_t ripple_start_ms = 0;
bool ripple_on = false;
int battery_shown = -1;
float battery_ema = -1.0f;
bool battery_charging = false;
uint32_t battery_log_ms = 0;
int battery_logged_percent = -2;
bool battery_logged_charging = false;
std::atomic<int32_t> battery_sample_level{-2};
std::atomic<bool> battery_sample_charging{false};
std::atomic<uint32_t> battery_sample_sequence{0};
uint32_t battery_consumed_sequence = 0;
ui::SettingsView settings_view;
float settings_anim_from = 0.0f, settings_anim_to = 0.0f;
uint32_t settings_anim_start_ms = 0;
bool settings_closing = false;
uint32_t last_settings_frame_ms = 0;
uint32_t last_settings_step_ms = 0;
int settings_touch_hit = ui::kHitNone;
bool volume_dragging = false;
bool volume_candidate = false;
bool touch_began = false;
int settings_sub = 0;                 // 0 = Brain screen, 1 = Volume screen
float sub_anim_from = 0.0f;
uint32_t sub_anim_start_ms = 0;
int settings_last_brain = -2;
int pending_swap_dir = 1;
uint32_t swap_start_ms = 0;
float voice_light = 0.0f;
float battery_fade = 1.0f;
uint32_t voice_fx_ms = 0;
std::atomic<uint8_t> ptt_mic_level{0};
uint32_t perf_frames = 0, perf_render_us = 0, perf_push_us = 0, perf_since_ms = 0;
uint32_t perf_loop_gap_max_us = 0;
uint32_t previous_loop_begin_us = 0;
uint32_t perf_bridge_loop_max_us = 0, perf_ui_poll_max_us = 0, perf_battery_poll_max_us = 0;
uint32_t perf_loop_body_max_us = 0, perf_m5_update_max_us = 0;

inline void observe_max_us(uint32_t& maximum, uint32_t elapsed) {
  if (elapsed > maximum) maximum = elapsed;
}

void power_monitor_worker(void*) {
  for (;;) {
    // PM1 status reads can wait on the shared I2C bus. Keep them off the UI,
    // audio and websocket loop; publish only scalar readings to the renderer.
    const int32_t level = M5.Power.getBatteryLevel();
    const bool charging = M5.Power.isCharging() == m5::Power_Class::is_charging;
    battery_sample_level.store(level, std::memory_order_relaxed);
    battery_sample_charging.store(charging, std::memory_order_relaxed);
    battery_sample_sequence.fetch_add(1, std::memory_order_release);
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

void haptic_tick() { pulse_haptic(45, 12); }

int current_brain_index() {
  if (!Bridge.ready()) return -1;
  if (strcmp(Bridge.modeText(), "feiyu") == 0) return 2;
  if (strcmp(Bridge.modeText(), "codex") == 0) return 3;
  const char* model = Bridge.chatModelText();
  if (strcmp(model, "hermes") == 0) return 1;
  if (strcmp(model, "companion") == 0) return 0;
  return -1;
}

void update_battery(uint32_t now) {
  (void)now;
  const uint32_t sequence = battery_sample_sequence.load(std::memory_order_acquire);
  if (sequence == battery_consumed_sequence) return;
  battery_consumed_sequence = sequence;
  const int32_t level = battery_sample_level.load(std::memory_order_relaxed);
  if (level >= 0 && level <= 100) {
    battery_ema = battery_ema < 0 ? static_cast<float>(level) : battery_ema * 0.8f + level * 0.2f;
    const int rounded = static_cast<int>(lroundf(battery_ema));
    if (battery_shown < 0 || abs(rounded - battery_shown) >= 1) battery_shown = rounded;
  }
  battery_charging = battery_sample_charging.load(std::memory_order_relaxed);
  if (battery_shown != battery_logged_percent || battery_charging != battery_logged_charging ||
      now - battery_log_ms >= 60000) {
    battery_logged_percent = battery_shown;
    battery_logged_charging = battery_charging;
    battery_log_ms = now;
    DEVLOG("BATTERY_STATUS pct=%d charging=%u gauge=board_percent_only",
           battery_shown, battery_charging ? 1 : 0);
  }
}

void start_ripple(float deg) {
  ripple_deg = deg;
  ripple_start_ms = millis();
  ripple_on = true;
}

void push_clip(const face::Rect& r) {
  if (r.empty()) return;
  // CO5300 windows are kept on even boundaries.
  int x0 = r.x0 & ~1, y0 = r.y0 & ~1, x1 = r.x1 | 1, y1 = r.y1 | 1;
  if (x1 >= kCanvasW) x1 = kCanvasW - 1;
  if (y1 >= kCanvasH) y1 = kCanvasH - 1;
  M5.Display.setClipRect(x0 + disp_ox, y0 + disp_oy, x1 - x0 + 1, y1 - y0 + 1);
  push_canvas();
  M5.Display.clearClipRect();
}

void log_face_perf(uint32_t now) {
  if (!perf_since_ms) perf_since_ms = now;
  if (now - perf_since_ms < 10000 || perf_frames == 0) return;
  DEVLOG("FACE_PERF fps=%lu render_us=%lu push_us=%lu half=%u gap=%lu body=%lu br=%lu ui=%lu bat=%lu m5=%lu",
         static_cast<unsigned long>(perf_frames * 1000 / (now - perf_since_ms)),
         static_cast<unsigned long>(perf_render_us / perf_frames),
         static_cast<unsigned long>(perf_push_us / perf_frames), face::halfRes() ? 1 : 0,
         static_cast<unsigned long>(perf_loop_gap_max_us), static_cast<unsigned long>(perf_loop_body_max_us),
         static_cast<unsigned long>(perf_bridge_loop_max_us), static_cast<unsigned long>(perf_ui_poll_max_us),
         static_cast<unsigned long>(perf_battery_poll_max_us), static_cast<unsigned long>(perf_m5_update_max_us));
  perf_frames = perf_render_us = perf_push_us = 0;
  perf_loop_gap_max_us = 0;
  perf_loop_body_max_us = 0;
  perf_bridge_loop_max_us = perf_ui_poll_max_us = perf_battery_poll_max_us = 0;
  perf_m5_update_max_us = 0;
  perf_since_ms = now;
}

void draw_stopwatch(bool full) {
  constexpr uint16_t panel = 0x082C;
  constexpr uint16_t foreground = 0xFFFF;
  constexpr uint16_t muted = 0xB5D7;
  constexpr uint16_t accent = 0x8E7F;
  const int cx = kCanvasW / 2;
  const int height = kCanvasH;
  const uint32_t now = millis();
  const uint32_t elapsed = stopwatch_time(now);
  const uint32_t countdown = kCountdownOptions[countdown_option];
  const uint32_t shown = countdown == 0 ? elapsed : countdown - (elapsed < countdown ? elapsed : countdown);
  stopwatch_last_draw = now;
  (void)full;  // The mascot and timer panel are composed into one complete frame.
  // Calm obsidian background from the face module (old oval eyes removed).
  if (face_ready) face::restore({0, 0, kCanvasW - 1, kCanvasH - 1});
  else character_canvas.fillScreen(TFT_BLACK);

  // Keep the character as the hero; the timer and controls occupy a compact,
  // stable glass-like panel near the bottom instead of repeatedly clearing the screen.
  character_canvas.fillRoundRect(22, height - 148, kCanvasW - 44, 132, 25, 0x082C);
  character_canvas.drawRoundRect(22, height - 148, kCanvasW - 44, 132, 25, accent);
  character_canvas.fillRoundRect(cx - 132, 16, 264, 48, 24, 0x082C);
  character_canvas.drawRoundRect(cx - 132, 16, 264, 48, 24, 0x6378);
  char timer_label[64];
  if (countdown) {
    snprintf(timer_label, sizeof(timer_label), "%lu 分钟倒计时 · %s",
             static_cast<unsigned long>(countdown / 60000),
             stopwatch_running ? "暂停后切换" : "点此切换");
  } else {
    snprintf(timer_label, sizeof(timer_label), "正计时 · %s",
             stopwatch_running ? "暂停后切换" : "点此切换");
  }
  label_on(character_canvas, timer_label, cx, 28,
           stopwatch_running ? muted : foreground);

  character_canvas.setTextColor(foreground, panel);
  character_canvas.setFont(&fonts::Font0);
  character_canvas.setTextSize(4);
  char value[48];
  snprintf(value, sizeof(value), "%02lu:%02lu.%02lu",
           static_cast<unsigned long>(shown / 60000),
           static_cast<unsigned long>(shown / 1000 % 60),
           static_cast<unsigned long>(shown / 10 % 100));
  character_canvas.drawCenterString(value, cx, height - 137);
  character_canvas.setTextSize(1);
  character_canvas.setTextColor(muted, panel);
  if (countdown_finished) {
    snprintf(value, sizeof(value), "时间到");
  } else if (lap_count) {
    snprintf(value, sizeof(value), "第 %lu 段  %lu.%02lu 秒",
             static_cast<unsigned long>(lap_count), static_cast<unsigned long>(last_split / 1000),
             static_cast<unsigned long>(last_split / 10 % 100));
  } else {
    snprintf(value, sizeof(value), "%s", stopwatch_running ? "计时中" : "待开始");
  }
  label_on(character_canvas, value, cx, height - 101, muted);

  const int button_y = height - 45;
  const int button_width = 148;
  character_canvas.fillRoundRect(cx - 164, button_y - 25, button_width, 48, 24,
                                stopwatch_running ? 0x42B3 : 0x236F);
  character_canvas.fillRoundRect(cx + 16, button_y - 25, button_width, 48, 24, 0x3134);
  if (stopwatch_button_a_down)
    character_canvas.drawRoundRect(cx - 164, button_y - 25, button_width, 48, 24, 0xFFFF);
  if (stopwatch_button_b_down)
    character_canvas.drawRoundRect(cx + 16, button_y - 25, button_width, 48, 24, 0xFFFF);
  const char* primary_label = stopwatch_running ? "暂停"
      : countdown_finished ? "重新开始" : "开始";
  label_on(character_canvas, primary_label, cx - 90, button_y - 17, foreground);
  const char* secondary_label = !stopwatch_running ? "切换计时" : (countdown ? "归零" : "分段");
  label_on(character_canvas, secondary_label,
           cx + 90, button_y - 17, foreground);
  ui::drawBattery(character_canvas, battery_shown, battery_charging, 470);
  push_canvas();
}

void handle_stopwatch_tap(bool physical = false, bool secondary = false) {
  const int height = kCanvasH;
  const uint32_t now = millis();
  const int dx = touch_x - kCanvasW / 2;
  if (!physical && touch_y >= 12 && touch_y <= 72 && abs(dx) <= 148) {
    if (stopwatch_running) return;
    countdown_option = (countdown_option + 1) % (sizeof(kCountdownOptions) / sizeof(kCountdownOptions[0]));
    countdown_finished = false;
    stopwatch_elapsed = last_lap_at = last_split = lap_count = 0;
  } else if ((physical && secondary && !stopwatch_running) ||
             (!physical && !stopwatch_running && touch_y >= height - 78 &&
              touch_y <= height - 15 && dx > 14 && dx <= 178)) {
    countdown_option = (countdown_option + 1) % (sizeof(kCountdownOptions) / sizeof(kCountdownOptions[0]));
    countdown_finished = false;
    stopwatch_elapsed = last_lap_at = last_split = lap_count = 0;
  } else if (physical || (touch_y >= height - 78 && touch_y <= height - 15 &&
                          abs(dx) >= 14 && abs(dx) <= 178)) {
    if (physical ? !secondary : dx < 0) {
      if (countdown_finished) {
        stopwatch_elapsed = 0;
        stopwatch_started = now;
        stopwatch_running = true;
        countdown_finished = false;
        last_lap_at = last_split = lap_count = 0;
      } else if (stopwatch_running) {
        stopwatch_elapsed = stopwatch_time(now);
        stopwatch_running = false;
      } else {
        stopwatch_started = now;
        stopwatch_running = true;
      }
    } else if (stopwatch_running && !kCountdownOptions[countdown_option]) {
      const uint32_t elapsed = stopwatch_time(now);
      last_split = elapsed - last_lap_at;
      last_lap_at = elapsed;
      ++lap_count;
    } else {
      stopwatch_running = false;
      countdown_finished = false;
      stopwatch_elapsed = last_lap_at = last_split = lap_count = 0;
    }
  }
}

uint32_t last_character_draw = 0;

const char* mode_name();

int current_brain_index();
uint32_t fallback_drawn_ms = 0;
int fallback_key = -1;
bool fallback_active = false;
// Never leave the screen black: without the SDF face draw plain eyes + brain
// name + battery, onto the canvas if it exists, else straight onto the panel.
void draw_fallback_screen(bool force) {
  const uint32_t now = millis();
  const int glyph = !Bridge.ready() ? 2 : 0;
  const int key = (current_brain_index() + 2) * 100000 + battery_shown * 100 + glyph * 10 + (battery_charging ? 1 : 0);
  if (!force && key == fallback_key && now - fallback_drawn_ms < 5000) return;
  fallback_key = key;
  fallback_drawn_ms = now;
  last_face_frame_ms = now;
  if (!fallback_active) {
    fallback_active = true;
    DEVLOG("FACE_FALLBACK active=1 canvas=%u", canvas_ok ? 1 : 0);
  }
  if (canvas_ok) {
    ui::drawFallback(character_canvas, kCanvasW / 2, kCanvasH / 2, current_brain_index(), battery_shown,
                     battery_charging, glyph);
    M5.Display.startWrite();
    push_canvas();
    M5.Display.endWrite();
  } else {
    M5.Display.startWrite();
    ui::drawFallback(M5.Display, M5.Display.width() / 2, M5.Display.height() / 2, current_brain_index(),
                     battery_shown, battery_charging, glyph);
    M5.Display.endWrite();
  }
}

void draw_voice_character(bool force = false) {
  if (!face_ready) {
    draw_fallback_screen(force);
    return;
  }
  if (fallback_active) {
    fallback_active = false;
    DEVLOG("FACE_FALLBACK active=0");
  }
  const uint32_t now = millis();
  last_character_draw = now;
  last_face_frame_ms = now;
  const bool listening = state == UiState::kWarming || state == UiState::kListening;
  // TTS audio is played as separate 40 ms blocks. Use the provider's whole
  // tts.start..tts.end interval so tiny queue gaps never flip the character
  // between speaking and thinking poses.
  const bool speaking = voice_is_speaking(
      Bridge.ttsActive(), Bridge.ttsPending() ||
          ((DuplexAudio.ready() ? DuplexAudio.playbackActive() : M5.Speaker.isPlaying()) && speaker_started));
  const bool thinking = Bridge.turnActive() && !listening && !speaking;
  const bool show_local_error = static_cast<int32_t>(local_error_until_ms - now) > 0;

  face::State fs = face::State::Idle;
  uint8_t energy = 0;
  int glyph = 0;
  if (!Bridge.ready()) {
    fs = face::State::Disconnected;
    glyph = 2;
  } else if (speaking) {
    fs = face::State::Speaking;
    energy = DuplexAudio.ready() ? DuplexAudio.playbackLevel()
                                 : static_cast<uint8_t>(150 + 70 * sinf(now * 0.025f));
  } else if (thinking) {
    fs = face::State::Thinking;
  } else if (listening) {
    fs = face::State::Listening;
    energy = DuplexAudio.ready() ? DuplexAudio.micLevel() : ptt_mic_level.load();
  } else if (show_local_error || Bridge.errorNoticeActive() || state == UiState::kError) {
    fs = face::State::Concerned;
  }
  face::setState(fs, energy);
  const int brain = current_brain_index();
  const ui::Brain& tint = brain >= 0 ? ui::kBrains[brain] : ui::kNoBrain;
  face::setTint(tint.r, tint.g, tint.b);
  face::setRim(0.0f);  // v3: the static rim is replaced by the voice light

  // Voice light: breathes with the mic while listening, with the speaker while
  // speaking, and settles to a slow low breath while thinking.
  float dt = voice_fx_ms ? (now - voice_fx_ms) / 1000.0f : 0.04f;
  if (dt > 0.2f) dt = 0.2f;
  voice_fx_ms = now;
  const float lv = energy / 255.0f;
  float light_target = 0.0f;
  if (fs == face::State::Listening) light_target = 0.30f + 0.70f * lv;
  else if (fs == face::State::Speaking) light_target = 0.22f + 0.78f * lv;
  else if (fs == face::State::Thinking) light_target = 0.22f + 0.12f * sinf(now * 0.0045f);
  const float rate = light_target > voice_light ? 18.0f : 6.0f;  // fast attack, slow release
  voice_light += (light_target - voice_light) * (1.0f - expf(-dt * rate));
  if (voice_light < 0.004f) voice_light = 0.0f;
  // The battery steps back while the light is on, unless it needs attention.
  const bool battery_alert = battery_charging || (battery_shown >= 0 && battery_shown <= 20);
  const float bf = (light_target > 0.0f && !battery_alert) ? 0.0f : 1.0f;
  battery_fade += (bf - battery_fade) * (1.0f - expf(-dt * 10.0f));
  if (fabsf(bf - battery_fade) < 0.02f) battery_fade = bf;

  ui::VoiceOverlay& ov = voice_compose.now;
  ov.battery = battery_shown;
  ov.charging = battery_charging;
  ov.battery_fade = battery_fade;
  ov.light = voice_light;
  ov.glyph = glyph;
  ov.brain = brain;
  ov.toast_brain = static_cast<int32_t>(brain_toast_until_ms - now) > 0
      ? brain_toast_index : -1;
  if (ripple_on) {
    const float t = static_cast<float>(now - ripple_start_ms) / kRippleMs;
    ov.ripple_deg = ripple_deg;
    ov.ripple_t = t >= 1.0f ? 1.0f : t;
    if (t >= 1.0f) ripple_on = false;
  } else {
    ov.ripple_t = 1.0f;
  }
  if (face_full_pending) {
    face::invalidate();
    face_full_pending = false;
  }
  const uint32_t t0 = micros();
  bool full = false;
  face::update(now, &full, ui::voiceOverlayFn, &voice_compose);
  face::Rect dirty_parts[2];
  const size_t dirty_count = face::lastDirtyRects(dirty_parts, 2);
  const uint32_t t1 = micros();
  M5.Display.startWrite();
  if (full) {
    push_canvas();
  } else {
    for (size_t i = 0; i < dirty_count; ++i) push_clip(dirty_parts[i]);
    for (int i = 0; i < voice_compose.count; ++i) push_clip(voice_compose.rects[i]);
  }
  M5.Display.endWrite();
  ++perf_frames;
  perf_render_us += t1 - t0;
  perf_push_us += micros() - t1;
}

float ease_out_cubic(float t) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

float settings_open_amount(uint32_t now) {
  const float t = static_cast<float>(now - settings_anim_start_ms) / kSettingsAnimMs;
  if (t >= 1.0f) return settings_anim_to;
  return settings_anim_from + (settings_anim_to - settings_anim_from) * ease_out_cubic(t);
}

float settings_pos(uint32_t now) {
  const float t = static_cast<float>(now - sub_anim_start_ms) / kSubAnimMs;
  const float to = static_cast<float>(settings_sub);
  if (t >= 1.0f) return to;
  return sub_anim_from + (to - sub_anim_from) * ease_out_cubic(t);
}

void set_settings_sub(int sub) {
  if (sub == settings_sub) return;
  sub_anim_from = settings_pos(millis());
  sub_anim_start_ms = millis();
  settings_sub = sub;
  haptic_tick();
}

void open_settings() {
  settings_anim_from = 0.0f;
  settings_anim_to = 1.0f;
  settings_anim_start_ms = millis();
  settings_closing = false;
  settings_sub = 0;
  sub_anim_from = 0.0f;
  sub_anim_start_ms = 0;
  settings_view.volume = volume_step / 10.0f;
  settings_view.swap = 1.0f;
  settings_last_brain = current_brain_index();
  settings_view.prev_brain = settings_last_brain;
}

void close_settings() {
  if (settings_closing) return;
  settings_anim_from = settings_open_amount(millis());
  settings_anim_to = 0.0f;
  settings_anim_start_ms = millis();
  settings_closing = true;
  haptic_tick();
}

bool settings_animating(uint32_t now) {
  if (now - settings_anim_start_ms < kSettingsAnimMs + kSettingsFrameMs) return true;
  if (now - sub_anim_start_ms < kSubAnimMs + kSettingsFrameMs) return true;
  if (now - swap_start_ms < kSwapAnimMs + kSettingsFrameMs) return true;
  if (current_brain_index() != settings_last_brain) return true;
  if (volume_dragging || settings_view.knob.active() || settings_view.name.active() ||
      settings_view.vol_row.active()) return true;
  for (const auto& d : settings_view.marks) if (d.active()) return true;
  return fabsf(settings_view.volume - volume_step / 10.0f) > 0.002f;
}

void draw_settings_page() {
  const uint32_t now = millis();
  if (!canvas_ok) {
    // no canvas to compose into: keep the fallback face visible instead
    settings_closing = false;
    page = Page::Voice;
    draw_fallback_screen(true);
    return;
  }
  float dt = last_settings_step_ms ? (now - last_settings_step_ms) / 1000.0f : 0.04f;
  if (dt > 0.1f) dt = 0.04f;
  last_settings_step_ms = now;
  last_settings_frame_ms = now;
  const float open = settings_open_amount(now);
  // The opening animation starts at exactly zero. drawSettings() clears the
  // whole canvas to black before drawing its zero-opacity contents, so its
  // first frame is a full black flash. Keep the already-rendered voice face
  // on screen for that frame; the first visible menu frame follows on the
  // next animation tick.
  if (!settings_closing && open <= 0.01f) {
    draw_voice_character(true);
    return;
  }
  ui::SettingsView& v = settings_view;
  const int brain = current_brain_index();
  if (brain != settings_last_brain) {
    // the bridge confirmed a new brain: slide the name, glance the little eyes
    v.prev_brain = settings_last_brain;
    v.swap_dir = pending_swap_dir;
    swap_start_ms = now;
    settings_last_brain = brain;
    pending_swap_dir = 1;
  }
  v.brain = brain;
  const float st = static_cast<float>(now - swap_start_ms) / kSwapAnimMs;
  v.swap = st >= 1.0f ? 1.0f : st;
  v.glance = v.swap < 1.0f ? sinf(3.14159f * v.swap) * v.swap_dir : 0.0f;
  const float target = volume_step / 10.0f;
  v.volume += (target - v.volume) * (1.0f - expf(-dt * 22.0f));
  v.volume_pct = volume_step * 10;
  v.open = open;
  v.pos = settings_pos(now);
  v.battery = battery_shown;
  v.charging = battery_charging;
  v.knob.down = volume_dragging;
  for (auto& d : v.marks) d.step(dt);
  v.name.step(dt);
  v.knob.step(dt);
  v.vol_row.step(dt);
  const uint32_t render_started_us = micros();
  ui::drawSettings(character_canvas, v);
  const uint32_t render_us = micros() - render_started_us;
  M5.Display.startWrite();
  const uint32_t push_started_us = micros();
  push_canvas();
  const uint32_t push_us = micros() - push_started_us;
  M5.Display.endWrite();
  DEVLOG("SETTINGS_PERF sub=%d open_pct=%u render_us=%lu push_us=%lu",
         settings_sub, static_cast<unsigned>(open * 100.0f),
         static_cast<unsigned long>(render_us), static_cast<unsigned long>(push_us));
  if (settings_closing && now - settings_anim_start_ms >= kSettingsAnimMs) {
    settings_closing = false;
    page = Page::Voice;
    face_full_pending = true;
    draw_voice_character(true);
  }
}

void settings_press_release() {
  for (auto& d : settings_view.marks) d.down = false;
  settings_view.name.down = false;
  settings_view.vol_row.down = false;
  volume_dragging = false;
  volume_candidate = false;
}

// Touch-down feedback and ring dragging on the settings screens.
void handle_settings_touch() {
  if (touch_began) {
    settings_touch_hit = ui::settingsHit(touch_start_x, touch_start_y, settings_sub);
    if (settings_touch_hit >= ui::kHitDot0 && settings_touch_hit <= ui::kHitDot3) {
      settings_view.marks[settings_touch_hit].down = true;
      haptic_tick();
    } else if (settings_touch_hit == ui::kHitName) {
      settings_view.name.down = true;
      haptic_tick();
    } else if (settings_touch_hit == ui::kHitVolRow) {
      settings_view.vol_row.down = true;
      haptic_tick();
    } else if (settings_touch_hit == ui::kHitRing) {
      // Delay ring capture until movement direction is known. A vertical
      // swipe from the outer ring must remain a page gesture, not a volume drag.
      volume_candidate = true;
      haptic_tick();
    }
  }
  if (volume_candidate && touch_active) {
    const int dx = touch_x - touch_start_x;
    const int dy = touch_y - touch_start_y;
    const int ax = abs(dx), ay = abs(dy);
    if (ay >= 30 && ay * 10 >= ax * 11) {
      volume_candidate = false;
    } else if (ax >= 20 || ay >= 20) {
      volume_candidate = false;
      volume_dragging = true;
    }
  }
  if (volume_dragging && touch_active) {
    float v;
    if (ui::volumeFromPoint(touch_x, touch_y, &v)) {
      set_volume_step(static_cast<int>(lroundf(v * 10.0f)));
    }
  }
}

const char* mode_name() {
  if (strcmp(Bridge.modeText(), "feiyu") == 0) return "DeepSeek Harness";
  if (strcmp(Bridge.modeText(), "codex") == 0) return "Codex";
  if (strcmp(Bridge.chatModelText(), "hermes") == 0) return "Hermes";
  if (strcmp(Bridge.chatModelText(), "companion") == 0) return "豆包";
  return "未连接";
}

void draw_ui() {
  static Page last_drawn_page = Page::Voice;
  if (page != last_drawn_page) {
    if (page == Page::Voice) face_full_pending = true;
    if (page == Page::Apps && last_drawn_page != Page::Apps) open_settings();
    last_drawn_page = page;
  }
  if (page == Page::Voice) {
    draw_voice_character(true);
    return;
  }
  if (page == Page::Apps) {
    draw_settings_page();
    return;
  }
  if (page == Page::Stopwatch) {
    draw_stopwatch(true);
    return;
  }
  const int cx = kCanvasW / 2;
  // Draw the complete non-voice page off-screen, then swap one full frame.
  // Clearing the physical panel first caused visible black flashes in menus.
  character_canvas.fillScreen(kBackground);
  if (page == Page::Settings) {
    label_on(character_canvas, "对话设置", cx, 79);
    // Name only: "对话大脑：DeepSeek Harness" would clip the 276 px button and
    // the round glass. The page title already says this is conversation settings.
    action(character_canvas, mode_name(), cx, 155, 300, 0x3152);
    label_on(character_canvas, "眼神会跟随对话状态", cx, 238, 0xADBF);
    label_on(character_canvas, "轻量动画 · 优先保证语音流畅", cx, 278, 0xADBF);
    action(character_canvas, "设备与音量", cx, 333, 260, 0x294C);
    label_on(character_canvas, "返回应用", cx, 410, 0xADBF);
  } else if (page == Page::Device) {
    label_on(character_canvas, "设备与音量", cx, 65);
    char value[32];
    snprintf(value, sizeof(value), "音量 %u%%", static_cast<unsigned>(volume_step * 10));
    label_on(character_canvas, value, cx, 117);
    action(character_canvas, "减小", cx - 70, 155, 116, 0x294C);
    action(character_canvas, "增大", cx + 70, 155, 116, 0x294C);
    action(character_canvas, "数据线配网", cx, 232, 254, 0x294C);
    action(character_canvas, "清除对话记忆", cx, 307, 254, 0x294C);
    label_on(character_canvas, "返回应用", cx, 388, 0xADBF);
  } else if (page == Page::Sound) {
    label_on(character_canvas, "深海声景", cx, 73);
    const char* options[] = {"关闭", "白噪音", "冥想"};
    for (int i = 0; i < 3; ++i)
      action(character_canvas, options[i], cx, 136 + i * 70, 244,
             static_cast<int>(soundscape) == i ? 0x1373 : 0x3152);
    label_on(character_canvas, "返回应用", cx, 365, 0xADBF);
  } else {
    const char* reply = Bridge.textLine();
    if (Bridge.ready() && reply[0]) {
      char brief[49] = {};
      size_t n = 0;
      size_t glyphs = 0;
      while (reply[n] && glyphs < 13) {
        const auto byte = static_cast<unsigned char>(reply[n]);
        const size_t bytes = byte < 0x80 ? 1 : byte < 0xE0 ? 2 : byte < 0xF0 ? 3 : 4;
        if (n + bytes >= sizeof(brief) || n + bytes > strlen(reply)) break;
        const bool latin = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z');
        if (latin) {
          brief[n] = ' ';
        } else {
          memcpy(brief + n, reply + n, bytes);
        }
        n += bytes;
        ++glyphs;
      }
      label_on(character_canvas, brief, cx, 359);
    }
    action(character_canvas, Bridge.ready() ? "按住说话" : "对讲暂不可用", cx, 387, 206,
           Bridge.ready() ? 0x1373 : 0x3152);
    for (int i = -1; i <= 1; ++i)
      character_canvas.fillCircle(cx + i * 16, kCanvasH - 22, i ? 3 : 5, 0xADBF);
  }
  ui::drawBattery(character_canvas, battery_shown, battery_charging);
  push_canvas();
}

// Runs on M5Unified's capture task. Queue fixed-size frames only; network I/O
// and display work stay in loop(). No full recording is accumulated in RAM.
void on_mic_block(void*, void* data, size_t length) {
  const UiState capture_state = state;
  // Keep the first completed block produced during microphone warm-up. The
  // warm-up delay controls the listening animation only; dropping this block
  // clipped the beginning of short PTT utterances.
  if ((capture_state != UiState::kWarming && capture_state != UiState::kListening) ||
      data == nullptr) return;
  Bridge.pushPcm(static_cast<const int16_t*>(data), length);
  {
    // level for the face / voice light (same scale as DuplexAudio::micLevel)
    const int16_t* pcm = static_cast<const int16_t*>(data);
    uint32_t acc = 0;
    for (size_t i = 0; i < length; ++i) acc += static_cast<uint32_t>(pcm[i] < 0 ? -pcm[i] : pcm[i]);
    const uint32_t lvl = length ? acc / length / 10 : 0;
    ptt_mic_level.store(static_cast<uint8_t>(lvl > 255 ? 255 : lvl));
  }
  const uint32_t now = millis();
  uint32_t unset = 0;
  mic_first_callback_ms.compare_exchange_strong(unset, now);
  mic_last_callback_ms.store(now);
  mic_callback_blocks.fetch_add(1);
  mic_captured_samples.fetch_add(static_cast<uint32_t>(length));
  // Keep the capture pipeline running from M5Unified's audio task. The main
  // loop also sends WSS packets and can block on TLS; scheduling the next
  // buffer here prevents network latency from dropping microphone buffers.
  if (mic_streaming.load(std::memory_order_acquire) && data != nullptr &&
      M5.Mic.record(static_cast<int16_t*>(data), length, kSampleRate, false)) {
    mic_record_requests.fetch_add(1);
  }
}

void begin_capture(const char* input_mode = "ptt") {
  local_error_until_ms = 0;
  local_error_text[0] = '\0';
  page = Page::Voice;
  last_character_draw = 0;
  stop_ambient_speaker();
  if (!Bridge.ready()) {
    pulse_haptic(190, 65);
    state = UiState::kReady;
    snprintf(local_error_text, sizeof(local_error_text), "%s", Bridge.statusText());
    local_error_until_ms = millis() + 4000;
    draw_ui();
    return;
  }
  if (Bridge.modeChangePending()) {
    pulse_haptic(125, 32);
    state = UiState::kReady;
    snprintf(local_error_text, sizeof(local_error_text), "%s", "大脑切换中，请稍候");
    local_error_until_ms = millis() + 1800;
    draw_ui();
    return;
  }
  if (DuplexAudio.ready()) {
    stop_ambient_speaker();
    if (!Bridge.startListening(Bridge.modeText())) {
      pulse_haptic(190, 65);
      state = UiState::kError;
      snprintf(local_error_text, sizeof(local_error_text), "连续语音未能启动");
      local_error_until_ms = millis() + 4000;
      draw_ui();
      return;
    }
    listen_start_pending = true;
    listen_start_deadline_ms = millis() + 15000;
    state = UiState::kWarming;
    pulse_haptic(58, 18);
    DEVLOG("DUPLEX_LISTEN_WAIT brain=%s\n", Bridge.modeText());
    draw_ui();
    return;
  }
  const bool barge_in = speaker_started || state == UiState::kPlaying;
  if (barge_in) {
    M5.Speaker.stop();
    pulse_haptic(150, 45);
    devlog_line("BARGE_IN source=button_A action=stop_playback_start_capture");
  } else {
    pulse_haptic(strcmp(input_mode, "long") == 0 ? 105 : 72,
                 strcmp(input_mode, "long") == 0 ? 42 : 24);
  }
  // A always owns the microphone: cancel an older turn even if its first audio
  // packet has not arrived yet, then start a fresh turn.
  Bridge.interruptTurn(strcmp(input_mode, "long") == 0
                           ? "long_button_start"
                           : "button_a_start");
  speaker_begin_failure_reported = false;
  if (!Bridge.startTurn(Bridge.modeText(), input_mode)) {
    pulse_haptic(190, 65);
    state = UiState::kError;
    snprintf(local_error_text, sizeof(local_error_text), "对话未能启动，请重试");
    local_error_until_ms = millis() + 4000;
    devlog_line("PTT_START_FAILED stage=turn_start");
    draw_ui();
    return;
  }
  M5.Speaker.end();
  speaker_started = false;
  reset_tts_buffers();
  state = UiState::kWarming;
  if (!M5.Mic.begin()) {
    Bridge.interruptTurn("mic_begin_failed");
    pulse_haptic(190, 65);
    state = UiState::kError;
    snprintf(local_error_text, sizeof(local_error_text), "麦克风启动失败，请重试");
    local_error_until_ms = millis() + 4000;
    devlog_line("C152_ERROR code=mic_begin_failed");
    draw_ui();
    return;
  }
  mic_started = true;
  capture_started_ms = millis();
  mic_record_requests.store(0);
  mic_callback_blocks.store(0);
  mic_captured_samples.store(0);
  mic_first_callback_ms.store(0);
  mic_last_callback_ms.store(0);
  mic_streaming.store(true, std::memory_order_release);
  for (size_t i = 0; i < 2; ++i) {
    if (M5.Mic.record(mic_blocks[i], kSamplesPerBlock, kSampleRate, false)) {
      mic_record_requests.fetch_add(1);
    }
  }
  if (mic_record_requests.load() == 0) {
    mic_streaming.store(false, std::memory_order_release);
    M5.Mic.end();
    mic_started = false;
    Bridge.interruptTurn("mic_record_failed");
    pulse_haptic(190, 65);
    state = UiState::kError;
    snprintf(local_error_text, sizeof(local_error_text), "麦克风未能开始录音");
    local_error_until_ms = millis() + 4000;
    devlog_line("C152_ERROR code=mic_record_request_failed");
    draw_ui();
    return;
  }
  mic_warmup_until_ms = capture_started_ms + 150;
  DEVLOG("PTT_START rate=16000 channels=1 format=pcm_s16le input_mode=%s\n", input_mode);
  draw_ui();
}

void end_capture() {
  if (!mic_started) return;
  if (DuplexAudio.ready()) {
    DuplexAudio.setMicrophoneEnabled(false);
    Bridge.stopListening();
    mic_started = false;
    state = UiState::kReady;
    last_character_draw = 0;
    pulse_haptic(125, 32);
    DEVLOG("DUPLEX_LISTEN_STOP hold_ms=%lu\n",
                  static_cast<unsigned long>(millis() - capture_started_ms));
    draw_ui();
    return;
  }
  const uint32_t released_at_ms = millis();
  mic_streaming.store(false, std::memory_order_release);
  // record() can leave two 100 ms buffers in flight when the key is released.
  // Let completed buffers reach on_mic_block before end(); M5Unified explicitly
  // drops unfinished requests on end(). Keep this bounded so a stuck capture
  // task cannot make PTT appear hung.
  const uint32_t drain_started_ms = millis();
  while (M5.Mic.isRecording() != 0 && millis() - drain_started_ms < 250) {
    delay(1);
  }
  M5.Mic.end();
  mic_started = false;
  ptt_mic_level.store(0);
  const uint32_t first_callback = mic_first_callback_ms.load();
  const uint32_t last_callback = mic_last_callback_ms.load();
  const uint32_t callback_span = first_callback && last_callback
      ? last_callback - first_callback : 0;
  Bridge.endTurn(released_at_ms - capture_started_ms,
                 mic_record_requests.load(), mic_callback_blocks.load(),
                 mic_captured_samples.load(), callback_span);
  pulse_haptic(125, 32);
  state = UiState::kReady;
  last_character_draw = 0;
  DEVLOG("PTT_STOP hold_ms=%lu record_requests=%lu callback_blocks=%lu samples=%lu callback_span_ms=%lu streaming=1\n",
                static_cast<unsigned long>(released_at_ms - capture_started_ms),
                static_cast<unsigned long>(mic_record_requests.load()),
                static_cast<unsigned long>(mic_callback_blocks.load()),
                static_cast<unsigned long>(mic_captured_samples.load()),
                static_cast<unsigned long>(callback_span));
  draw_ui();
}

void stop_playback() {
  if (mic_started) {
    mic_streaming.store(false, std::memory_order_release);
    M5.Mic.end();
    mic_started = false;
  }
  M5.Speaker.stop();
  M5.Speaker.end();
  speaker_started = false;
  reset_tts_buffers();
  Bridge.interruptTurn("button_b_stop");
  pulse_haptic(145, 42);
  state = UiState::kStopped;
  devlog_line("PLAYBACK_STOP button=B");
  draw_ui();
}

void update_touch() {
  const auto count = M5.Touch.getCount();
  if (count > 0) {
    const auto point = M5.Touch.getDetail(0);
    if (!touch_active) {
      touch_start_x = point.x - disp_ox;
      touch_start_y = point.y - disp_oy;
      touch_began = true;
    }
    touch_active = true;
    touch_x = point.x - disp_ox;
    touch_y = point.y - disp_oy;
  } else if (touch_active) {
    touch_active = false;
    touch_released = true;
  }
}

void finish_remote_diagnostic(const char* status) {
  uint32_t mic_samples = 0, mic_rms = 0, mic_peak = 0;
  DuplexAudio.diagnosticMicProbeResult(mic_samples, mic_rms, mic_peak);
  if (!remote_diagnostic.mic_probe_started) mic_samples = mic_rms = mic_peak = 0;
  const bool button_a_sampled = M5.BtnA.isPressed();
  const bool button_b_sampled = M5.BtnB.isPressed();
  const int touch_count = M5.Touch.getCount();
  C152DiagnosticResult result{
      status,
      face_ready,
      DuplexAudio.ready(),
      DuplexAudio.microphoneEnabled(),
      mic_samples,
      mic_rms,
      mic_peak,
      remote_diagnostic.speaker_test_started ? DuplexAudio.diagnosticToneSamples() : 0,
      haptic_available,
      remote_diagnostic.haptic_commanded,
      button_a_sampled,
      button_b_sampled,
      static_cast<uint8_t>(touch_count < 0 ? 0 : touch_count > 255 ? 255 : touch_count),
      static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
  };
  DEVLOG("DIAG_LOCAL face=%u audio=%u mic_on=%u mic_n=%lu mic_rms=%lu mic_peak=%lu spk_n=%lu btn_a=%u btn_b=%u touch_n=%d",
         face_ready ? 1 : 0, DuplexAudio.ready() ? 1 : 0,
         DuplexAudio.microphoneEnabled() ? 1 : 0,
         static_cast<unsigned long>(mic_samples), static_cast<unsigned long>(mic_rms),
         static_cast<unsigned long>(mic_peak),
         static_cast<unsigned long>(remote_diagnostic.speaker_test_started ? DuplexAudio.diagnosticToneSamples() : 0),
         button_a_sampled ? 1 : 0, button_b_sampled ? 1 : 0, touch_count);
  draw_ui();
  Bridge.reportDiagnosticResult(remote_diagnostic.request, result);
  remote_diagnostic = {};
}

void begin_remote_diagnostic_if_requested() {
  if (remote_diagnostic.active) return;
  C152DiagnosticRequest request{};
  if (!Bridge.takeDiagnosticRequest(request)) return;
  const bool busy = mic_started || listen_start_pending || Bridge.turnActive() ||
                    Bridge.continuousListening() || Bridge.ttsActive() || Bridge.ttsPending() ||
                    DuplexAudio.microphoneEnabled() || DuplexAudio.playbackActive() || state == UiState::kPlaying ||
                    state == UiState::kWarming;
  remote_diagnostic = {};
  remote_diagnostic.request = request;
  remote_diagnostic.started_ms = millis();
  if (busy) {
    finish_remote_diagnostic("busy");
    return;
  }
  remote_diagnostic.active = true;
  if (DuplexAudio.startDiagnosticMicProbe(320)) {
    remote_diagnostic.mic_probe_started = true;
    remote_diagnostic.stage = 1;
    DEVLOG("DIAG_LOCAL start=1 mic_probe_ms=320 audio_upload=0");
  } else {
    remote_diagnostic.stage = 2;
    DEVLOG("DIAG_LOCAL mic_probe=unavailable");
  }
}

void advance_remote_diagnostic() {
  if (!remote_diagnostic.active) return;
  if (millis() - remote_diagnostic.started_ms > 45000) {
    finish_remote_diagnostic("timeout");
    return;
  }
  if (remote_diagnostic.stage == 1) {
    if (!DuplexAudio.diagnosticMicProbeDone()) return;
    DuplexAudio.diagnosticMicProbeResult(remote_diagnostic.mic_samples,
                                         remote_diagnostic.mic_rms,
                                         remote_diagnostic.mic_peak);
    remote_diagnostic.stage = 2;
  } else if (remote_diagnostic.stage == 2) {
    if (DuplexAudio.startDiagnosticTone(120)) {
      remote_diagnostic.speaker_test_started = true;
      remote_diagnostic.stage = 3;
      DEVLOG("DIAG_LOCAL speaker_tone_ms=120 amplitude=1200");
    } else {
      remote_diagnostic.stage = 4;
      DEVLOG("DIAG_LOCAL speaker_tone=unavailable");
    }
  } else if (remote_diagnostic.stage == 3) {
    if (!DuplexAudio.diagnosticToneDone()) return;
    remote_diagnostic.haptic_commanded = pulse_haptic(72, 25);
    remote_diagnostic.stage = 4;
  } else if (remote_diagnostic.stage == 4) {
    const bool ok = face_ready && DuplexAudio.ready() &&
                    remote_diagnostic.mic_samples >= 3000 &&
                    remote_diagnostic.speaker_test_started &&
                    DuplexAudio.diagnosticToneSamples() >= 1000;
    finish_remote_diagnostic(ok ? "ok" : "partial");
  }
}
}  // namespace

void setup() {
  auto config = M5.config();
  config.fallback_board = m5::board_t::board_M5StopWatch;
  M5.begin(config);
  M5.Display.setRotation(0);
  // Put a tiny, low-cost face on screen before codec/network/PSRAM setup.
  // These synchronous initializers can take many seconds; waiting until the
  // composed face is ready made a healthy boot look like a black-screen hang.
  M5.Display.fillScreen(TFT_BLACK);
  const int splash_cx = M5.Display.width() / 2;
  const int splash_cy = M5.Display.height() / 2;
  M5.Display.fillEllipse(splash_cx - 52, splash_cy, 27, 42, TFT_WHITE);
  M5.Display.fillEllipse(splash_cx + 52, splash_cy, 27, 42, TFT_WHITE);
  M5.Speaker.setBufferReleaseCallback(nullptr, on_tts_buffer_released);
  Serial.begin(115200);
  devlog_begin();
  haptic_available =
      (M5.Power.getPowerOutputCaps() & m5::Power_Class::cap_set_vibration) != 0;
  if (xTaskCreatePinnedToCore(power_monitor_worker, "c152_power_monitor", 3072, nullptr, 1,
                              nullptr, 0) != pdPASS) {
    DEVLOG("C152_POWER_MONITOR worker=0 reason=task_create_failed");
  } else {
    DEVLOG("C152_POWER_MONITOR worker=1 core=0 interval_ms=5000");
  }
  if (haptic_available) {
    haptic_queue = xQueueCreate(1, sizeof(HapticRequest));
    if (haptic_queue == nullptr ||
        xTaskCreatePinnedToCore(haptic_worker, "c152_haptic", 3072, nullptr, 2,
                                nullptr, 0) != pdPASS) {
      if (haptic_queue != nullptr) {
        vQueueDelete(haptic_queue);
        haptic_queue = nullptr;
      }
      haptic_available = false;
      DEVLOG("C152_HAPTIC worker=0 reason=task_create_failed");
    } else {
      DEVLOG("C152_HAPTIC worker=1 core=0");
    }
  } else {
    DEVLOG("C152_HAPTIC worker=0 reason=unsupported");
  }
#ifdef C152_DIAGNOSTICS
  // Diagnostics must never hold boot hostage waiting for a USB serial monitor.
  devlog_line("C152_DIAGNOSTICS boot=1 credentials=redacted");
#endif
  DEVLOG("C152_BOOT boot=%s fw=%s", devlog_boot_id(), __DATE__ " " __TIME__);
  DEVLOG("C152_BOARD id=%d\n", static_cast<int>(M5.getBoard()));
  {
    const bool had = rtc_magic == 0xC152F00Du;
    DEVLOG("C152_RESET reason=%d name=%s prev_up_s=%lu", static_cast<int>(esp_reset_reason()),
           reset_reason_text(),
           had ? static_cast<unsigned long>(rtc_last_up_s) : 0ul);
    rtc_magic = 0xC152F00Du;
    rtc_last_up_s = 0;
  }
  M5.Mic.setBufferReleaseCallback(nullptr, on_mic_block);
  load_volume();
  DuplexAudio.setVolumeStep(volume_step);
  const bool duplex_audio_ready = DuplexAudio.begin();
  Bridge.begin();
  character_canvas.setPsram(true);
  character_canvas.setColorDepth(16);
  {
    const int pw = M5.Display.width(), ph = M5.Display.height();
    disp_ox = (pw - kCanvasW) / 2;
    disp_oy = (ph - kCanvasH) / 2;
    DEVLOG("DISPLAY w=%d h=%d rot=%d depth=%d canvas=%dx%d off=%d,%d", pw, ph,
           static_cast<int>(M5.Display.getRotation()), static_cast<int>(M5.Display.getColorDepth()),
           kCanvasW, kCanvasH, disp_ox, disp_oy);
  }
  DEVLOG("PSRAM_BEFORE_CANVAS free=%u largest=%u",
         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
  character_canvas.createSprite(kCanvasW, kCanvasH);
  canvas_ok = character_canvas.getBuffer() != nullptr && character_canvas.width() == kCanvasW;
  DEVLOG("CANVAS ok=%u w=%d h=%d depth=%d", canvas_ok ? 1 : 0, static_cast<int>(character_canvas.width()),
         static_cast<int>(character_canvas.height()), static_cast<int>(character_canvas.getColorDepth()));
  voice_compose.canvas = &character_canvas;
  face_ready = canvas_ok && face::begin(&character_canvas);
  // the voice light is optional: the face runs without it
  const bool light_ok = face_ready && ui::voiceLightBegin();
  DEVLOG("FACE_INIT ok=%u light=%u why=%s psram_free=%u largest=%u", face_ready ? 1 : 0, light_ok ? 1 : 0,
         canvas_ok ? face::initError() : "canvas_alloc_failed",
         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
  update_battery(millis());
  DEVLOG("C152 audio_ready=%u mode=%s\n", duplex_audio_ready ? 1 : 0,
                duplex_audio_ready ? "duplex_candidate" : "ptt_fallback");
  draw_ui();
}

void loop() {
  const uint32_t loop_begin_us = micros();
  if (previous_loop_begin_us != 0) {
    const uint32_t gap = loop_begin_us - previous_loop_begin_us;
    if (gap > perf_loop_gap_max_us) perf_loop_gap_max_us = gap;
  }
  previous_loop_begin_us = loop_begin_us;
  const uint32_t m5_update_started_us = micros();
  M5.update();
  observe_max_us(perf_m5_update_max_us, micros() - m5_update_started_us);
  const uint32_t bridge_loop_started_us = micros();
  Bridge.loop();
  observe_max_us(perf_bridge_loop_max_us, micros() - bridge_loop_started_us);
  const int active_brain = current_brain_index();
  if (observed_brain_index == -2) {
    observed_brain_index = active_brain;
  } else if (active_brain != observed_brain_index) {
    if (page == Page::Voice && observed_brain_index >= 0 && active_brain >= 0) {
      brain_toast_index = active_brain;
      brain_toast_until_ms = millis() + 3000;
      // Tie the home-screen transition to the server-confirmed brain change,
      // not the button press. Fast taps can be queued or coalesced by Bridge;
      // animating at confirmation prevents a ripple for a switch that never
      // actually became active.
      start_ripple(ui::kBtnBDeg);
      DEVLOG("BRAIN_TOAST brain=%d duration_ms=3000", active_brain);
    }
    observed_brain_index = active_brain;
  }
  begin_remote_diagnostic_if_requested();
  advance_remote_diagnostic();
  const uint32_t ui_poll_started_us = micros();
  update_touch();
  observe_max_us(perf_ui_poll_max_us, micros() - ui_poll_started_us);

  if (page == Page::Apps) handle_settings_touch();
  touch_began = false;

  // Server-side failures are otherwise only visible for four seconds. Give
  // each new error one short tactile cue, without repeating while the notice
  // remains active or blocking the audio/network loop.
  const bool bridge_error_notice_active = Bridge.errorNoticeActive();
  if (bridge_error_notice_active && !last_bridge_error_notice_active) {
    pulse_haptic(180, 55);
  }
  last_bridge_error_notice_active = bridge_error_notice_active;

  if (mic_started && (!Bridge.ready() || !Bridge.turnActive())) {
    if (DuplexAudio.ready()) {
      DuplexAudio.setMicrophoneEnabled(false);
    } else {
      mic_streaming.store(false, std::memory_order_release);
      M5.Mic.end();
    }
    mic_started = false;
    state = Bridge.ready() ? UiState::kError : UiState::kReady;
    DEVLOG("PTT_ABORT reason=%s\n", Bridge.ready() ? "turn_cancelled" : "bridge_disconnected");
    draw_ui();
  }
  if (listen_start_pending) {
    if (!Bridge.ready() || !Bridge.continuousListening() ||
        static_cast<int32_t>(millis() - listen_start_deadline_ms) >= 0) {
      listen_start_pending = false;
      if (Bridge.continuousListening()) Bridge.stopListening();
      state = UiState::kError;
      snprintf(local_error_text, sizeof(local_error_text), "%s",
               Bridge.ready() ? "连接语音服务超时" : Bridge.statusText());
      local_error_until_ms = millis() + 4000;
      DEVLOG("DUPLEX_LISTEN_FAILED stage=provider_ready bridge=%u listening=%u ready=%u wait_ms=%lu",
             Bridge.ready() ? 1 : 0, Bridge.continuousListening() ? 1 : 0,
             Bridge.continuousListeningReady() ? 1 : 0,
             static_cast<unsigned long>(millis() - (listen_start_deadline_ms - 15000)));
      pulse_haptic(190, 65);
      draw_ui();
    } else if (Bridge.continuousListeningReady()) {
      listen_start_pending = false;
      DuplexAudio.setMicrophoneEnabled(true);
      mic_started = true;
      capture_started_ms = millis();
      state = UiState::kListening;
      pulse_haptic(72, 24);
      DEVLOG("DUPLEX_LISTEN_START brain=%s\n", Bridge.modeText());
      draw_ui();
    }
  }
  if (speaker_started && !Bridge.ready() && !DuplexAudio.ready()) {
    M5.Speaker.stop();
    M5.Speaker.end();
    speaker_started = false;
    reset_tts_buffers();
    state = UiState::kReady;
    draw_ui();
  }
  if (touch_released) {
    touch_released = false;
    if (!M5.BtnA.isPressed()) {
      const int dx = touch_x - touch_start_x;
      const int dy = touch_y - touch_start_y;
      const TouchGesture gesture = classify_touch(dx, dy);
      const int tap_x = touch_start_x;
      const int tap_y = touch_start_y;
      const int x = tap_x - kCanvasW / 2;
      const int hit = settings_touch_hit;
      if (page == Page::Apps) settings_press_release();
      settings_touch_hit = ui::kHitNone;
      if (page == Page::Apps && hit == ui::kHitRing &&
          gesture != TouchGesture::VerticalSwipe) {
        // A tap sets the value; non-vertical drags adjust it continuously.
        // Vertical swipes from the ring still navigate between menu pages.
        if (gesture == TouchGesture::Tap) {
          float value;
          if (ui::volumeFromPoint(tap_x, tap_y, &value))
            set_volume_step(static_cast<int>(lroundf(value * 10.0f)));
        }
      } else if (gesture == TouchGesture::VerticalSwipe) {
        if (page == Page::Apps) {
          // Face -> Brain -> Volume going up; back down the same way
          if (dy < 0 && settings_sub == 0) set_settings_sub(1);
          else if (dy > 0 && settings_sub == 1) set_settings_sub(0);
          else if (dy > 0) close_settings();
        } else if (page == Page::Voice && dy < 0) {
          page = Page::Apps;
          haptic_tick();
        }
      } else if (gesture == TouchGesture::HorizontalSwipe && page == Page::Apps && settings_sub == 0) {
        // pager: swipe left = next brain, right = previous
        const int cur = current_brain_index() < 0 ? 0 : current_brain_index();
        const int next = (cur + (dx < 0 ? 1 : ui::kBrainCount - 1)) % ui::kBrainCount;
        pending_swap_dir = dx < 0 ? 1 : -1;
        if (Bridge.selectChatModel(kUiBrainModels[next])) haptic_tick();
      } else if (gesture == TouchGesture::Tap) {
        if (page == Page::Apps) {
          if (settings_sub == 0 && hit >= ui::kHitDot0 && hit <= ui::kHitDot3) {
            pending_swap_dir = hit >= current_brain_index() ? 1 : -1;
            Bridge.selectChatModel(kUiBrainModels[hit]);
          } else if (settings_sub == 0 && hit == ui::kHitName) {
            pending_swap_dir = 1;
            Bridge.cycleChatModel();
          } else if (settings_sub == 0 && hit == ui::kHitVolRow) {
            set_settings_sub(1);
          } else {
            close_settings();
          }
        } else if (page == Page::Stopwatch) {
          // Use the original touch-down point so finger drift on release does
          // not move a tap across a stopwatch control boundary.
          const int saved_x = touch_x;
          const int saved_y = touch_y;
          touch_x = tap_x;
          touch_y = tap_y;
          handle_stopwatch_tap();
          touch_x = saved_x;
          touch_y = saved_y;
        } else if ((page == Page::Sound || page == Page::Settings || page == Page::Device) &&
                   tap_y >= (page == Page::Sound ? 350 : 375) && tap_y <= 422 && abs(x) <= 90) {
          page = Page::Apps;
        } else if (page == Page::Settings && abs(x) <= 138) {
          if (tap_y >= 147 && tap_y <= 204) {
            Bridge.cycleChatModel();
          } else if (tap_y >= 302 && tap_y <= 365) {
            page = Page::Device;
          }
        } else if (page == Page::Device && abs(x) <= 127) {
          if (tap_y >= 147 && tap_y <= 204) {
            if (x <= -12) set_volume_step(volume_step - 1);
            if (x >= 12) set_volume_step(volume_step + 1);
          } else if (tap_y >= 224 && tap_y <= 281 && !Bridge.turnActive()) {
            Bridge.openUsbSetup();
            page = Page::Voice;
          } else if (tap_y >= 299 && tap_y <= 356 && Bridge.ready()) {
            Bridge.clearChatHistory();
            page = Page::Voice;
          }
        } else if (page == Page::Sound && abs(x) <= 122 && tap_y >= 128 && tap_y < 325) {
          const int pos = tap_y - 128;
          if (pos % 70 <= 57) {
            soundscape = static_cast<Soundscape>(pos / 70);
            stop_ambient_speaker();
            ambient_sample_position = 0;
          }
        }
      }
      draw_ui();
    }
  }

  const char* bridge_status = Bridge.statusText();
  const char* bridge_text = Bridge.textLine();
  const bool status_changed = strncmp(bridge_status, last_bridge_status, sizeof(last_bridge_status)) != 0;
  const bool text_changed = strncmp(bridge_text, last_bridge_text, sizeof(last_bridge_text)) != 0;
  const char* chat_model = Bridge.chatModelText();
  const bool model_changed = strcmp(chat_model, last_chat_model) != 0;
  if (status_changed || text_changed || model_changed) {
    snprintf(last_chat_model, sizeof(last_chat_model), "%s", chat_model);
    snprintf(last_bridge_status, sizeof(last_bridge_status), "%s", bridge_status);
    snprintf(last_bridge_text, sizeof(last_bridge_text), "%s", bridge_text);
    if (page == Page::Voice && !mic_started && !speaker_started &&
        state != UiState::kStopped) draw_voice_character(true);
  }

  // A normally preempts playback immediately. On the stopwatch page, defer its
  // short-click action until release so a hold can enter PTT without starting
  // or resetting the timer first.
  if (M5.BtnA.wasPressed()) {
    DEVLOG("BUTTON_A event=pressed page=%u mic=%u bridge=%u\n",
                  static_cast<unsigned>(page), mic_started ? 1 : 0,
                  Bridge.ready() ? 1 : 0);
    if (page == Page::Stopwatch) {
      // Defer the stopwatch click until release so a hold can start PTT.
      stopwatch_a_pending = true;
      stopwatch_a_hold_consumed = false;
      stopwatch_button_a_down = true;
      pulse_haptic(58, 18);
      draw_stopwatch(false);
    } else {
      if (page == Page::Voice) {
        face::setPressed(true);
        start_ripple(ui::kBtnADeg);
      }
      if (mic_started) end_capture();
      else if (listen_start_pending) {
        listen_start_pending = false;
        Bridge.stopListening();
        state = UiState::kReady;
        snprintf(local_error_text, sizeof(local_error_text), "%s", "正在关闭麦克风");
        local_error_until_ms = millis() + 1800;
        draw_ui();
      } else begin_capture();
    }
  }
  if (page == Page::Stopwatch && stopwatch_a_pending && M5.BtnA.wasHold() &&
      !stopwatch_a_hold_consumed) {
    stopwatch_a_hold_consumed = true;
    begin_capture("long");
  }
  if (state == UiState::kWarming && mic_started && millis() >= mic_warmup_until_ms) {
    state = UiState::kListening;
    draw_ui();
  }
  if (M5.BtnA.wasReleased()) {
    face::setPressed(false);
    if (stopwatch_a_pending && !stopwatch_a_hold_consumed &&
               page == Page::Stopwatch) {
      handle_stopwatch_tap(true);
      draw_ui();
    }
    stopwatch_a_pending = false;
    stopwatch_a_hold_consumed = false;
    stopwatch_button_a_down = false;
    if (page == Page::Stopwatch) draw_stopwatch(false);
  }

  if (M5.BtnB.wasPressed() && page == Page::Stopwatch) {
    // As with A, short-click behavior runs on release; a hold is PTT.
    stopwatch_b_pending = true;
    stopwatch_b_hold_consumed = false;
    stopwatch_button_b_down = true;
    pulse_haptic(58, 18);
    draw_stopwatch(false);
  } else if (M5.BtnB.wasPressed()) {
    DEVLOG("BUTTON_B event=pressed page=%u bridge=%u\n",
                  static_cast<unsigned>(page), Bridge.ready() ? 1 : 0);
    if (page == Page::Apps) {
      settings_view.name.down = true;
      pending_swap_dir = 1;
    }
    Bridge.cycleChatModel();
    pulse_haptic(65, 22);
    draw_ui();
  }
  if (M5.BtnB.wasReleased() && page == Page::Apps) settings_view.name.down = false;
  if (page == Page::Stopwatch && stopwatch_b_pending && M5.BtnB.wasHold() &&
      !stopwatch_b_hold_consumed) {
    stopwatch_b_hold_consumed = true;
    if (Bridge.ready() && !mic_started) {
      blue_long_capture = true;
      begin_capture("long");
      if (!mic_started) blue_long_capture = false;
    } else if (!Bridge.ready()) {
      previous_page = page;
      page = Page::Apps;
      draw_ui();
    }
  }
  if (M5.BtnB.wasReleased() && stopwatch_b_pending) {
    if (!stopwatch_b_hold_consumed && page == Page::Stopwatch) {
      handle_stopwatch_tap(true, true);
      draw_ui();
    }
    stopwatch_b_pending = false;
    stopwatch_b_hold_consumed = false;
    stopwatch_button_b_down = false;
    if (page == Page::Stopwatch) draw_stopwatch(false);
  }
  if (M5.BtnB.wasReleased() && blue_long_capture) {
    blue_long_capture = false;
    end_capture();
  }

  if (Bridge.turnActive()) stop_ambient_speaker();
  const bool tts_work_pending = Bridge.ttsActive() || Bridge.ttsPending();
  if (DuplexAudio.ready()) {
    if (tts_work_pending && !speaker_started) {
      speaker_started = true;
      tts_drain_started_ms = 0;
      speaker_begin_failure_reported = false;
      state = UiState::kPlaying;
      Bridge.reportPlayback("speaker_started");
      draw_ui();
    } else if (speaker_started && !tts_work_pending && !DuplexAudio.playbackActive()) {
      if (tts_drain_started_ms == 0) tts_drain_started_ms = millis();
      if (millis() - tts_drain_started_ms >= kTtsDrainMs) {
        speaker_started = false;
        tts_drain_started_ms = 0;
        state = mic_started ? UiState::kListening : UiState::kReady;
        Bridge.reportPlayback("speaker_drained");
        draw_ui();
      }
    } else {
      tts_drain_started_ms = 0;
    }
  } else if (!mic_started && tts_work_pending && !speaker_started) {
    if (M5.Speaker.begin()) {
      M5.Speaker.setVolume(speaker_volume(false));
      speaker_started = true;
      tts_drain_started_ms = 0;
      speaker_begin_failure_reported = false;
      Bridge.reportPlayback("speaker_started");
    } else if (!speaker_begin_failure_reported) {
      speaker_begin_failure_reported = true;
      devlog_line("PLAYBACK_ERROR code=speaker_begin_failed");
      Bridge.reportPlayback("speaker_begin_failed");
    }
  }
  if (!DuplexAudio.ready() && !mic_started && speaker_started) {
    // M5Unified reads playRaw buffers asynchronously. Keep stable buffers in
    // flight and recycle them only after the speaker release callback fires.
    for (size_t i = 0; i < kTtsBufferCount && Bridge.ttsPending(); ++i) {
      bool expected = false;
      if (!tts_frame_busy[i].compare_exchange_strong(
              expected, true, std::memory_order_acq_rel)) continue;
      if (!Bridge.takeTtsFrame(tts_frames[i], kTtsFrameSamples)) {
        tts_frame_busy[i].store(false, std::memory_order_release);
        break;
      }
      if (!M5.Speaker.playRaw(tts_frames[i], kTtsFrameSamples, kSampleRate, false, 1, 0)) {
        tts_frame_busy[i].store(false, std::memory_order_release);
        devlog_line("PLAYBACK_QUEUE_REJECTED");
        continue;
      }
      if (state != UiState::kPlaying) {
        state = UiState::kPlaying;
        draw_ui();
      }
    }

    bool any_buffer_busy = false;
    for (auto& busy : tts_frame_busy) {
      any_buffer_busy |= busy.load(std::memory_order_acquire);
    }
    if (!Bridge.ttsActive() && !Bridge.ttsPending() && !any_buffer_busy &&
        !M5.Speaker.isPlaying()) {
      if (tts_drain_started_ms == 0) tts_drain_started_ms = millis();
      if (millis() - tts_drain_started_ms >= kTtsDrainMs) {
        M5.Speaker.end();
        speaker_started = false;
        tts_drain_started_ms = 0;
        state = UiState::kReady;
        Bridge.reportPlayback("speaker_drained");
        draw_ui();
      }
    } else {
      tts_drain_started_ms = 0;
    }
  }
  play_soundscape();
  const uint32_t countdown = kCountdownOptions[countdown_option];
  if (stopwatch_running && countdown && stopwatch_time(millis()) >= countdown) {
    stopwatch_running = false;
    stopwatch_elapsed = countdown;
    countdown_finished = true;
    pulse_haptic(175, 95);
    if (page == Page::Stopwatch) draw_stopwatch(true);
  }
  // Avoid full-screen JPEG decode while recording: the capture requests and
  // WebSocket uplink share this main loop. Hold the current listening pose so
  // animation work cannot stretch 40 ms PCM frames into a slower stream.
  // During continuous capture, limit face rendering to 10 fps so JPEG/SDF work
  // cannot starve the websocket sender; restore 30 fps during spoken playback.
  {
    // PTT capture is callback-driven (on_mic_block re-queues buffers from the
    // audio task), so the loop is free to animate. During PTT the face runs at
    // 22 fps in half resolution to leave the loop time for the WebSocket uplink.
    const bool ptt_capture = mic_started && !DuplexAudio.ready();
    face::forceHalfRes(ptt_capture ? 1 : -1);
    const uint32_t face_period = ptt_capture ? kFacePttFrameMs
        : Bridge.continuousListening() ? kFaceAudioFrameMs
        : (mic_started || speaker_started) ? kFacePlaybackFrameMs : kFaceFrameMs;
    if (page == Page::Voice && millis() - last_face_frame_ms >= face_period) {
      draw_voice_character();
    }
    if (page == Page::Apps && settings_animating(millis()) &&
        millis() - last_settings_frame_ms >= kSettingsFrameMs) {
      draw_settings_page();
    }
    const uint32_t battery_poll_started_us = micros();
    update_battery(millis());
    observe_max_us(perf_battery_poll_max_us, micros() - battery_poll_started_us);
    save_volume_if_due();
    log_face_perf(millis());
  }
  if (page == Page::Stopwatch && !mic_started &&
      millis() - stopwatch_last_draw >= kAnimationFrameMs) {
    draw_stopwatch(false);
  }
  // Observability: log state edges (page, UI state, mic, speaker) once each.
  {
    static UiState last_logged_state = state.load();
    const UiState cur_state = state.load();
    static Page last_logged_page = page;
    static bool last_logged_mic = mic_started;
    static bool last_logged_speaker = speaker_started;
    static bool last_logged_bridge = false;
    if (cur_state != last_logged_state) {
      DEVLOG("UI_STATE from=%u to=%u page=%u", static_cast<unsigned>(last_logged_state),
             static_cast<unsigned>(cur_state), static_cast<unsigned>(page));
      last_logged_state = cur_state;
    }
    if (page != last_logged_page) {
      DEVLOG("PAGE from=%u to=%u", static_cast<unsigned>(last_logged_page), static_cast<unsigned>(page));
      last_logged_page = page;
    }
    if (mic_started != last_logged_mic) {
      DEVLOG("MIC %s listen=%u ready=%u", mic_started ? "on" : "off",
             Bridge.continuousListening() ? 1 : 0, Bridge.continuousListeningReady() ? 1 : 0);
      last_logged_mic = mic_started;
    }
    if (speaker_started != last_logged_speaker) {
      DEVLOG("SPEAKER %s backlog=%u", speaker_started ? "on" : "off",
             static_cast<unsigned>(Bridge.ttsBacklogFrames()));
      last_logged_speaker = speaker_started;
    }
    if (Bridge.ready() != last_logged_bridge) {
      DEVLOG("BRIDGE_READY %u mode=%s", Bridge.ready() ? 1 : 0, Bridge.modeText());
      last_logged_bridge = Bridge.ready();
    }
  }
  observe_max_us(perf_loop_body_max_us, micros() - loop_begin_us);
  rtc_last_up_s = millis() / 1000;
  M5.delay(5);
}
