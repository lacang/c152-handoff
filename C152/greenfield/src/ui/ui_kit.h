// C152 UI kit - "Obsidian and lamplight" (v3).
// Direction: the screen is a black obsidian disc and the character is warm light
// inside it. All ink is warm white or a warm grey tinted from the same hue (never
// neutral grey). Each brain is a colour temperature of that light (ember, cobalt,
// sea, moss) and shows up in one place: the voice light at the bottom rim and the
// eye glow. One idea per screen: Face -> (swipe up) Brain -> (swipe up) Volume.
// Type: Nunito Light numerals (rounded terminals echo the pill eyes) and Noto Sans
// CJK SC Regular for names. Pure M5GFX, so the SDL simulator runs the same code.
#pragma once
#include <M5GFX.h>
#include <cstdint>
#include "../face/face.h"

namespace ui {

// ---- palette tokens (the only colours used by the UI)
struct Rgb { uint8_t r, g, b; };
constexpr Rgb kInk{246, 238, 226};    // primary text / eyes' white
constexpr Rgb kInk2{158, 146, 132};   // secondary text (warm grey, 7:1 on black)
constexpr Rgb kInk3{64, 57, 50};      // inactive marks
constexpr Rgb kTrack{40, 36, 32};     // control tracks
constexpr Rgb kLow{255, 104, 82};     // low battery / mic-off slash
constexpr Rgb kCharge{124, 222, 148}; // charging
constexpr Rgb kWarn{255, 184, 77};    // no network

struct Brain { const char* name; uint8_t r, g, b; };
constexpr int kBrainCount = 4;
// Order on the Brain screen: companion, Hermes, Feiyu, Codex.
extern const Brain kBrains[kBrainCount];
extern const Brain kNoBrain;

inline uint16_t rgb(int r, int g, int b) {
  return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xFF) >> 3));
}

// Physical buttons, as angles on the dial (0 = 3 o'clock, clockwise).
// KEY A (yellow) sits upper-left, KEY B (blue) upper-right (M5 docs / init() badge sheet).
constexpr float kBtnADeg = 225.f;
constexpr float kBtnBDeg = 315.f;

// ---- press feedback (Apple-style): 0.94 scale + ~18% dim in ~80 ms, springy release
struct Press {
  float x = 0, v = 0;  // 0 rest .. 1 pressed (overshoots slightly below 0 on release)
  bool down = false;
  void step(float dt);
  float scale() const { return 1.f - 0.06f * x; }
  float dim() const { float c = x < 0 ? 0 : (x > 1 ? 1 : x); return 1.f - 0.18f * c; }
  bool active() const { return down || x > 0.003f || x < -0.003f || v > 0.01f || v < -0.01f; }
};

// ---- battery: exact %, fixed bottom-centre spot
constexpr int kBatteryY = 446;
face::Rect batteryRect(int cy = kBatteryY);
void drawBattery(LGFX_Sprite& c, int pct, bool charging, int cy = kBatteryY, float fade = 1.f);

// ---- glyphs (drawn shapes, not font glyphs)
constexpr int kGlyphY = 372;
face::Rect glyphRect(int cy = kGlyphY);
void drawMicOff(lgfx::LGFXBase& c, int cx, int cy);
void drawWifiOff(lgfx::LGFXBase& c, int cx, int cy);
void drawSpeaker(LGFX_Sprite& c, int cx, int cy, float s, uint16_t col);

// ---- fallback screen: plain eyes + brain name + battery, drawn without the SDF
// face or any PSRAM buffer, straight onto a sprite or the panel. Used when the
// face cannot start so the screen is never black.
void drawFallback(lgfx::LGFXBase& d, int cx, int cy, int brain, int battery, bool charging, int glyph);

// ---- edge ripple for physical buttons
face::Rect rippleRect(float deg);
void drawRipple(LGFX_Sprite& c, float deg, float t, const Brain& tint);  // t 0..1
face::Rect brainToastRect();
void drawBrainToast(LGFX_Sprite& c, int brain);

// ---- voice light: a crescent of brain-coloured light on the bottom rim that
// breathes with the microphone / speaker level. Replaces the static rim glow.
bool voiceLightBegin();
face::Rect voiceLightRect();
void drawVoiceLight(float level, const Brain& tint);  // additive into the face canvas

// ---- settings: two screens, one idea each
struct SettingsView {
  int brain = 0;          // -1 unknown
  int prev_brain = 0;     // for the sideways swap
  float swap = 1.f;       // 0..1 progress of a brain change
  int swap_dir = 1;       // +1 = next (content moves left)
  float glance = 0.f;     // -1..1 little eyes look sideways
  float volume = 1.f;     // 0..1 (displayed, may be animated)
  int volume_pct = 100;   // numeral
  float open = 1.f;       // 0..1 eased enter / leave
  float pos = 0.f;        // 0 = Brain screen .. 1 = Volume screen
  Press marks[kBrainCount];
  Press name, knob, vol_row;
  int battery = -1;
  bool charging = false;
};
void drawSettings(LGFX_Sprite& c, const SettingsView& v);
enum Hit { kHitDot0 = 0, kHitDot1, kHitDot2, kHitDot3, kHitName, kHitRing, kHitBlank, kHitVolRow, kHitNone = -1 };
// sub: 0 = Brain screen, 1 = Volume screen
int settingsHit(int x, int y, int sub);
// Volume 0..1 for a point on/near the ring; false when outside the arc span.
bool volumeFromPoint(int x, int y, float* out);

// ---- main-face overlays, composed inside face::update() (see face.h)
struct VoiceOverlay {
  int battery = -1;
  bool charging = false;
  float battery_fade = 1.f;  // battery steps back while the voice light is on
  int glyph = 0;             // 0 none, 1 mic-off, 2 no-Wi-Fi
  float light = 0.f;         // voice light 0..1
  float ripple_deg = kBtnADeg;
  float ripple_t = 1.f;      // 0..1 progress, >=1 = inactive
  int brain = 0;
  int toast_brain = -1;      // transient route confirmation on the home face
};
struct VoiceCompose {
  LGFX_Sprite* canvas = nullptr;
  VoiceOverlay now, drawn;
  face::Rect rects[4];
  int count = 0;
};
void voiceOverlayFn(const face::Rect& eye_area, bool full, void* ctx);

}  // namespace ui
