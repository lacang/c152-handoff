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
uint32_t last_display_update_ms = 0;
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
bool haptic_available = false;
bool haptic_active = false;
bool last_bridge_error_notice_active = false;
uint32_t haptic_stop_at_ms = 0;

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
// Use a stronger out-of-box level; the device's speaker was clear but too quiet
// at the prior 50% setting. The on-screen slider still allows lowering it.
uint8_t volume_step = 8;

void set_volume_from_touch(int x) {
  const int left = 78;
  const int right = M5.Display.width() - 78;
  const int bounded = x < left ? left : x > right ? right : x;
  const uint8_t next = static_cast<uint8_t>((bounded - left) * 10 / (right - left));
  if (next == volume_step) return;
  volume_step = next;
  DuplexAudio.setVolumeStep(volume_step);
  M5.Speaker.setVolume(static_cast<uint8_t>(volume_step * 24));
}

uint8_t speaker_volume(bool ambient) {
  return volume_step * (ambient ? 12 : 24);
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

void pulse_haptic(uint8_t strength, uint16_t duration_ms) {
  if (!haptic_available || strength == 0 || duration_ms == 0) return;
  haptic_active = M5.Power.setVibration(strength);
  if (haptic_active) haptic_stop_at_ms = millis() + duration_ms;
}

void update_haptic() {
  if (haptic_active && static_cast<int32_t>(millis() - haptic_stop_at_ms) >= 0) {
    M5.Power.setVibration(0);
    haptic_active = false;
  }
}

constexpr size_t kAmbientSamples = 1600;
int16_t ambient_frame[kAmbientSamples];
uint32_t ambient_sample_position = 0;
uint32_t noise_state = 0xC1521234;
bool ambient_speaker = false;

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

// Roll back the high-cost mascot renderer to the known simple black-screen
// face. Keep only two native M5GFX ellipses so the display cannot starve PTT.
void draw_character_base(M5Canvas& canvas, uint32_t now) {
  (void)now;
  const float scale = static_cast<float>(M5.Display.width()) / 468.0f;
  const int cx = M5.Display.width() / 2;
  const int cy = M5.Display.height() / 2;
  const int dx = static_cast<int>(48.0f * scale);
  const int eye_w = static_cast<int>(19.0f * scale);
  const int eye_h = static_cast<int>(31.0f * scale);
  canvas.fillScreen(TFT_BLACK);
  canvas.fillEllipse(cx - dx, cy - static_cast<int>(14.0f * scale), eye_w, eye_h, TFT_WHITE);
  canvas.fillEllipse(cx + dx, cy - static_cast<int>(14.0f * scale), eye_w, eye_h, TFT_WHITE);
}

void draw_stopwatch(bool full) {
  constexpr uint16_t background = 0x0843;
  constexpr uint16_t panel = 0x082C;
  constexpr uint16_t foreground = 0xFFFF;
  constexpr uint16_t muted = 0xB5D7;
  constexpr uint16_t accent = 0x8E7F;
  const int cx = M5.Display.width() / 2;
  const int height = M5.Display.height();
  const uint32_t now = millis();
  const uint32_t elapsed = stopwatch_time(now);
  const uint32_t countdown = kCountdownOptions[countdown_option];
  const uint32_t shown = countdown == 0 ? elapsed : countdown - (elapsed < countdown ? elapsed : countdown);
  stopwatch_last_draw = now;
  (void)full;  // The mascot and timer panel are composed into one complete frame.
  draw_character_base(character_canvas, now);

  // Keep the character as the hero; the timer and controls occupy a compact,
  // stable glass-like panel near the bottom instead of repeatedly clearing the screen.
  character_canvas.fillRoundRect(22, height - 148, M5.Display.width() - 44, 132, 25, 0x082C);
  character_canvas.drawRoundRect(22, height - 148, M5.Display.width() - 44, 132, 25, accent);
  character_canvas.fillRoundRect(cx - 132, 16, 264, 48, 24, 0x082C);
  character_canvas.drawRoundRect(cx - 132, 16, 264, 48, 24, 0x6378);
  char timer_label[40];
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
  char value[32];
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
  character_canvas.pushSprite(0, 0);
}

void handle_stopwatch_tap(bool physical = false, bool secondary = false) {
  const int height = M5.Display.height();
  const uint32_t now = millis();
  const int dx = touch_x - M5.Display.width() / 2;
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

const char* state_text() {
  switch (state) {
    case UiState::kReady: return Bridge.statusText();
    case UiState::kWarming: return "正在打开麦克风";
    case UiState::kListening: return "麦克风已开启，直接说话";
    case UiState::kPlaying: return "正在回应";
    case UiState::kStopped: return "已停止";
    case UiState::kError: return "语音连接异常";
  }
  return "连接异常";
}

uint32_t last_character_draw = 0;
char last_character_status[48] = "";
bool last_character_status_visible = false;

const char* mode_name();

void draw_voice_character(bool force = false) {
  const uint32_t now = millis();
  const bool listening = state == UiState::kWarming || state == UiState::kListening;
  // TTS audio is played as separate 40 ms blocks. Use the provider's whole
  // tts.start..tts.end interval so tiny queue gaps never flip the character
  // between speaking and thinking poses.
  const bool speaking = voice_is_speaking(
      Bridge.ttsActive(), Bridge.ttsPending() ||
          ((DuplexAudio.ready() ? DuplexAudio.playbackActive() : M5.Speaker.isPlaying()) && speaker_started));
  const bool thinking = Bridge.turnActive() && !listening && !speaking;
  const bool show_local_error = static_cast<int32_t>(local_error_until_ms - now) > 0;
  const bool show_status = !Bridge.ready() || Bridge.turnActive() ||
                           Bridge.errorNoticeActive() || show_local_error;
  const char* visible_status = show_local_error ? local_error_text
      : listening ? "麦克风已开启，直接说话"
                  : Bridge.statusText();
  const bool status_changed = show_status != last_character_status_visible ||
      strncmp(visible_status, last_character_status, sizeof(last_character_status)) != 0;
  if (!force && !status_changed && now - last_character_draw < kAnimationFrameMs) return;
  last_character_draw = now;
  last_character_status_visible = show_status;
  snprintf(last_character_status, sizeof(last_character_status), "%s", visible_status);

  draw_character_base(character_canvas, now);

  const int width = M5.Display.width();
  const int height = M5.Display.height();
  const int cx = width / 2;
  // Keep a small state pill visible while the server is working. Without it,
  // repeated A/B presses look like the first press was ignored and cancel the
  // active turn through the intentional barge-in path.
  if (show_status) {
    character_canvas.fillRoundRect(48, 12, M5.Display.width() - 96, 38, 19, 0x2128);
    label_on(character_canvas, visible_status, M5.Display.width() / 2, 17, TFT_WHITE);
  }
  if (mic_started) {
    const float breathe = 0.5f + 0.5f * sinf(static_cast<float>(now) * 0.004f);
    const int radius = 5 + static_cast<int>(breathe * 3.0f);
    character_canvas.fillCircle(cx, height - 32, radius + 7, TFT_BLACK);
    character_canvas.fillCircle(cx, height - 32, radius, 0xF800);
  }
  character_canvas.pushSprite(0, 0);

}

const char* mode_name() {
  if (strcmp(Bridge.modeText(), "feiyu") == 0) return "大肥鱼";
  if (strcmp(Bridge.chatModelText(), "hermes") == 0) return "赫尔墨斯";
  if (strcmp(Bridge.chatModelText(), "companion") == 0) return "日常陪伴";
  return "未连接";
}

void draw_ui() {
  if (page == Page::Voice) {
    draw_voice_character(true);
    return;
  }
  if (page == Page::Apps) {
    // Keep the home view underneath the compact menu so opening it does not
    // replace the main visual with a separate app grid.
    draw_voice_character(true);
    const int cx = M5.Display.width() / 2;
    const int panel_x = 30;
    const int panel_y = 110;
    const int panel_w = M5.Display.width() - 60;
    character_canvas.fillRoundRect(panel_x, panel_y, panel_w, 252, 28, 0x2128);
    character_canvas.drawRoundRect(panel_x, panel_y, panel_w, 252, 28, 0xBDF7);
    label_on(character_canvas, "智能体", cx, 130, 0xFFFF);
    char current_agent[40];
    snprintf(current_agent, sizeof(current_agent), "当前：%s", mode_name());
    action(character_canvas, current_agent, cx, 190, panel_w - 54, 0x3152);
    char volume_label[24];
    snprintf(volume_label, sizeof(volume_label), "音量 %u%%", static_cast<unsigned>(volume_step * 10));
    label_on(character_canvas, volume_label, cx, 256, 0xFFFF);
    const int track_left = 78;
    const int track_right = M5.Display.width() - 78;
    const int track_y = 322;
    character_canvas.fillRoundRect(track_left, track_y - 7, track_right - track_left, 14, 7, 0x630C);
    const int thumb_x = track_left + (track_right - track_left) * volume_step / 10;
    character_canvas.fillRoundRect(track_left, track_y - 7, thumb_x - track_left, 14, 7, 0xFFFF);
    character_canvas.fillCircle(thumb_x, track_y, 16, 0xFFFF);
    label_on(character_canvas, "下滑或点空白关闭", cx, 352, 0xCE79);
    character_canvas.pushSprite(0, 0);
    return;
  }
  if (page == Page::Stopwatch) {
    draw_stopwatch(true);
    return;
  }
  const int cx = M5.Display.width() / 2;
  const int cy = M5.Display.height() / 2;
  // Draw the complete non-voice page off-screen, then swap one full frame.
  // Clearing the physical panel first caused visible black flashes in menus.
  character_canvas.fillScreen(kBackground);
  if (page == Page::Settings) {
    label_on(character_canvas, "对话设置", cx, 79);
    char line[48];
    snprintf(line, sizeof(line), "对话大脑：%s", mode_name());
    action(character_canvas, line, cx, 155, 276, 0x3152);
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
      character_canvas.fillCircle(cx + i * 16, M5.Display.height() - 22, i ? 3 : 5, 0xADBF);
  }
  character_canvas.pushSprite(0, 0);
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
      touch_start_x = point.x;
      touch_start_y = point.y;
    }
    touch_active = true;
    touch_x = point.x;
    touch_y = point.y;
  } else if (touch_active) {
    touch_active = false;
    touch_released = true;
  }
}
}  // namespace

void setup() {
  auto config = M5.config();
  config.fallback_board = m5::board_t::board_M5StopWatch;
  M5.begin(config);
  M5.Speaker.setBufferReleaseCallback(nullptr, on_tts_buffer_released);
  Serial.begin(115200);
  devlog_begin();
  haptic_available =
      (M5.Power.getPowerOutputCaps() & m5::Power_Class::cap_set_vibration) != 0;
  DEVLOG("C152_HAPTIC available=%u\n", haptic_available ? 1 : 0);
#ifdef C152_DIAGNOSTICS
  const uint32_t serial_wait_until = millis() + 7000;
  while (!Serial && static_cast<int32_t>(serial_wait_until - millis()) > 0) delay(10);
  devlog_line("C152_DIAGNOSTICS boot=1 credentials=redacted");
#endif
  DEVLOG("C152_BOOT boot=%s fw=%s", devlog_boot_id(), __DATE__ " " __TIME__);
  DEVLOG("C152_BOARD id=%d\n", static_cast<int>(M5.getBoard()));
  M5.Display.setRotation(0);
  M5.Mic.setBufferReleaseCallback(nullptr, on_mic_block);
  DuplexAudio.setVolumeStep(volume_step);
  const bool duplex_audio_ready = DuplexAudio.begin();
  Bridge.begin();
  character_canvas.setPsram(true);
  character_canvas.setColorDepth(16);
  character_canvas.createSprite(M5.Display.width(), M5.Display.height());
  DEVLOG("C152 audio_ready=%u mode=%s\n", duplex_audio_ready ? 1 : 0,
                duplex_audio_ready ? "duplex_candidate" : "ptt_fallback");
  draw_ui();
}

void loop() {
  M5.update();
  Bridge.loop();
  update_touch();

  if (page == Page::Apps && touch_active && touch_y >= 292 && touch_y <= 350) {
    set_volume_from_touch(touch_x);
  }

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
      pulse_haptic(190, 65);
      devlog_line("DUPLEX_LISTEN_FAILED stage=provider_ready");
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
      const int x = tap_x - M5.Display.width() / 2;
      const int y = tap_y - M5.Display.height() / 2;
      if (gesture == TouchGesture::VerticalSwipe) {
        if (page == Page::Apps && dy > 0) page = Page::Voice;
        else if (page == Page::Voice && dy < 0) page = Page::Apps;
      } else if (gesture == TouchGesture::Tap) {
        if (page == Page::Apps) {
          if (tap_y >= 160 && tap_y <= 232) {
            Bridge.cycleChatModel();
            pulse_haptic(65, 22);
          } else if (tap_y >= 292 && tap_y <= 350) {
            set_volume_from_touch(tap_x);
          } else {
            page = Page::Voice;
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
            if (x <= -12 && volume_step > 0) --volume_step;
            if (x >= 12 && volume_step < 10) ++volume_step;
            DuplexAudio.setVolumeStep(volume_step);
            M5.Speaker.setVolume(speaker_volume(ambient_speaker));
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
    Bridge.cycleChatModel();
    pulse_haptic(65, 22);
    draw_ui();
  }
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
  if (page == Page::Voice && !mic_started &&
      millis() - last_character_draw >= kAnimationFrameMs) {
    draw_voice_character();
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
  update_haptic();
  M5.delay(5);
}
