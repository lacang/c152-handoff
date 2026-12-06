#include "ui_kit.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(ARDUINO)
#include <esp_heap_caps.h>
#endif
#include "fonts/vlw_num_small.h"
#include "fonts/vlw_cjk_title.h"
#include "fonts/vlw_cjk_title_mid.h"
#include "fonts/vlw_cjk_small.h"

namespace ui {

const Brain kBrains[kBrainCount] = {
    {"豆包", 255, 152, 82},               // companion: ember
    {"Hermes", 98, 150, 255},             // Hermes: cobalt
    {"DeepSeek Harness", 52, 208, 196},  // Feiyu: sea
    {"Codex", 156, 222, 92},     // Codex: moss
};
const Brain kNoBrain = {"未连接", 150, 138, 124};

namespace {
constexpr int kCx = 240, kCy = 240;
// Everything stays inside r <= 230: the glass shows about r 233.
constexpr float kRingR = 218.f, kRingW = 6.f;
constexpr float kArc0 = 135.f, kArcSpan = 270.f;
// Brain screen layout (baseline positions at rest)
constexpr int kEyesY = 150, kNameY = 238, kMarksY = 306, kVolRowY = 370;
constexpr int kMarkOn = 28, kMarkOff = 10, kMarkGap = 10, kMarkH = 5;
// Volume screen
constexpr int kSpeakerY = 150, kNumBase = 300;
// how far content travels between screens
constexpr float kRise = 30.f, kSlide = 64.f, kSwapX = 52.f;

inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline float ease_out(float t) { t = clamp01(t); return 1.f - (1.f - t) * (1.f - t) * (1.f - t); }
inline uint16_t col(const Rgb& c, float k) {
  k = clamp01(k);
  return rgb(static_cast<int>(c.r * k), static_cast<int>(c.g * k), static_cast<int>(c.b * k));
}
inline uint16_t col(const Brain& c, float k) { return col(Rgb{c.r, c.g, c.b}, k); }

void arc(LGFX_Sprite& c, float r_in, float r_out, float a0, float a1, uint16_t cc) {
  // LGFX arcs: degrees clockwise from 3 o'clock; split across 360.
  if (a1 <= a0) return;
  if (a1 > 360.f && a0 < 360.f) {
    c.fillArc(kCx, kCy, r_in, r_out, a0, 360.f, cc);
    c.fillArc(kCx, kCy, r_in, r_out, 0.f, a1 - 360.f, cc);
  } else if (a0 >= 360.f) {
    c.fillArc(kCx, kCy, r_in, r_out, a0 - 360.f, a1 - 360.f, cc);
  } else {
    c.fillArc(kCx, kCy, r_in, r_out, a0, a1, cc);
  }
}
inline void polar(float deg, float r, float* x, float* y) {
  float a = deg * 0.01745329f;
  *x = kCx + r * cosf(a);
  *y = kCy + r * sinf(a);
}
inline int marks_width() { return kMarkOn + (kBrainCount - 1) * (kMarkOff + kMarkGap); }

// voice light mask
constexpr int kLx0 = 60, kLy0 = 352, kLx1 = 419, kLy1 = 474;
uint8_t* g_light = nullptr;
}  // namespace

void Press::step(float dt) {
  // press-in: stiff, critically damped (~80 ms); release: under-damped spring (~220 ms, small overshoot)
  const float k = down ? 900.f : 420.f, d = down ? 60.f : 17.f;
  const float target = down ? 1.f : 0.f;
  int n = dt > 0.012f ? 4 : 1;
  float h = dt / n;
  for (int i = 0; i < n; ++i) { v += ((target - x) * k - v * d) * h; x += v * h; }
}

// ---------------------------------------------------------------- battery
face::Rect batteryRect(int cy) { return {180, cy - 16, 299, cy + 15}; }

void drawBattery(LGFX_Sprite& c, int pct, bool charging, int cy, float fade) {
  if (pct < 0 || fade <= 0.01f) return;
  if (pct > 100) pct = 100;
  const bool low = pct <= 20 && !charging;
  const Rgb tone = charging ? kCharge : (low ? kLow : kInk2);
  const uint16_t cc = col(tone, fade);
  char text[8];
  snprintf(text, sizeof(text), "%d%%", pct);
  c.loadFont(vlw_num_small);
  c.setTextDatum(textdatum_t::middle_left);
  c.setTextColor(cc);
  const int tw = c.textWidth(text);
  const int bolt_w = charging ? 16 : 0;
  int x = kCx - (tw + bolt_w) / 2;
  if (charging) {
    const float bx = x + 5.f, by = cy;
    c.fillTriangle(bx + 3, by - 9, bx - 5, by + 1, bx + 1, by + 1, cc);
    c.fillTriangle(bx - 1, by - 1, bx + 5, by - 1, bx - 3, by + 9, cc);
    x += bolt_w;
  }
  c.drawString(text, x, cy + 1);
  c.unloadFont();
}

// ---------------------------------------------------------------- glyphs
face::Rect glyphRect(int cy) { return {206, cy - 26, 273, cy + 25}; }

void drawMicOff(lgfx::LGFXBase& c, int cx, int cy) {
  const uint16_t body = col(kInk2, 1.f);
  const uint16_t slash = col(kLow, 1.f);
  c.fillSmoothRoundRect(cx - 6, cy - 15, 12, 20, 6, body);
  c.fillArc(cx, cy - 3, 9.f, 11.5f, 0.f, 180.f, body);
  c.drawWideLine(cx, cy + 10, cx, cy + 15, 1.3f, body);
  c.drawWideLine(cx - 15, cy - 16, cx + 15, cy + 16, 4.0f, TFT_BLACK);
  c.drawWideLine(cx - 15, cy - 16, cx + 15, cy + 16, 1.4f, slash);
}

void drawWifiOff(lgfx::LGFXBase& c, int cx, int cy) {
  const uint16_t cc = col(kWarn, 1.f);
  for (float r : {8.f, 15.f, 22.f}) c.fillArc(cx, cy + 10, r - 2.6f, r, 225.f, 315.f, cc);
  c.fillSmoothCircle(cx, cy + 10, 2, cc);
  c.drawWideLine(cx - 17, cy - 15, cx + 17, cy + 16, 4.0f, TFT_BLACK);
  c.drawWideLine(cx - 17, cy - 15, cx + 17, cy + 16, 1.4f, cc);
}

void drawSpeaker(LGFX_Sprite& c, int cx, int cy, float s, uint16_t cc) {
  // body + cone + two sound waves, drawn (no icon font)
  const float x = cx - 9 * s;
  c.fillRect(static_cast<int>(x - 7 * s), static_cast<int>(cy - 4 * s), static_cast<int>(6 * s), static_cast<int>(8 * s), cc);
  c.fillTriangle(x - 2 * s, cy - 4 * s, x + 7 * s, cy - 11 * s, x + 7 * s, cy + 11 * s, cc);
  c.fillTriangle(x - 2 * s, cy - 4 * s, x - 2 * s, cy + 4 * s, x + 7 * s, cy + 11 * s, cc);
  for (float r : {7.f, 13.f}) {
    c.fillArc(static_cast<int>(x + 7 * s), cy, r * s, r * s + 2.2f * s, 318.f, 360.f, cc);
    c.fillArc(static_cast<int>(x + 7 * s), cy, r * s, r * s + 2.2f * s, 0.f, 42.f, cc);
  }
}

// ---------------------------------------------------------------- fallback
void drawFallback(lgfx::LGFXBase& d, int cx, int cy, int brain, int battery, bool charging, int glyph) {
  const Brain& br = (brain >= 0 && brain < kBrainCount) ? kBrains[brain] : kNoBrain;
  d.fillScreen(TFT_BLACK);
  // eyes: two warm pills, same proportions as the SDF face at rest
  for (int s : {-1, 1}) d.fillSmoothRoundRect(cx + s * 64 - 27, cy - 82, 54, 104, 27, col(kInk, 1.f));
  // brain name in its colour
  d.loadFont(vlw_cjk_title_mid);
  d.setTextDatum(textdatum_t::middle_center);
  d.setTextColor(col(br, 1.f));
  const char* sp = strchr(br.name, ' ');
  if (sp && sp[1] && sp - br.name < 24) {
    char first[24];
    memcpy(first, br.name, sp - br.name);
    first[sp - br.name] = 0;
    d.drawString(first, cx, cy + 74);
    d.drawString(sp + 1, cx, cy + 120);
  } else {
    d.drawString(br.name, cx, cy + 86);
  }
  d.unloadFont();
  if (glyph == 1) drawMicOff(d, cx, cy + 160);
  else if (glyph == 2) drawWifiOff(d, cx, cy + 160);
  if (battery >= 0) {
    char text[8];
    snprintf(text, sizeof(text), "%d%%", battery > 100 ? 100 : battery);
    const bool low = battery <= 20 && !charging;
    d.loadFont(vlw_num_small);
    d.setTextDatum(textdatum_t::middle_center);
    d.setTextColor(col(charging ? kCharge : (low ? kLow : kInk2), 1.f));
    d.drawString(text, cx, cy + 206);
    d.unloadFont();
  }
}

// ---------------------------------------------------------------- ripple
face::Rect rippleRect(float deg) {
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
  for (float a = deg - 30.f; a <= deg + 30.f; a += 5.f)
    for (float r : {198.f, 232.f}) {
      float x, y;
      polar(a, r, &x, &y);
      x0 = fminf(x0, x); y0 = fminf(y0, y); x1 = fmaxf(x1, x); y1 = fmaxf(y1, y);
    }
  face::Rect rr{static_cast<int>(x0) - 2, static_cast<int>(y0) - 2, static_cast<int>(x1) + 2, static_cast<int>(y1) + 2};
  if (rr.x0 < 0) rr.x0 = 0;
  if (rr.y0 < 0) rr.y0 = 0;
  if (rr.x1 > 479) rr.x1 = 479;
  if (rr.y1 > 479) rr.y1 = 479;
  return rr;
}

void drawRipple(LGFX_Sprite& c, float deg, float t, const Brain& tint) {
  if (t >= 1.f) return;
  const float fade = (1.f - t) * (1.f - t);
  const float spread = 10.f + 18.f * t;
  // soft band brightest at the glass edge: warm white with a hint of the brain
  const float steps[3][2] = {{224.f, 230.f}, {214.f, 224.f}, {200.f, 214.f}};
  const float gains[3] = {0.85f, 0.42f, 0.16f};
  const Rgb mix{static_cast<uint8_t>(tint.r * 0.3f + kInk.r * 0.7f), static_cast<uint8_t>(tint.g * 0.3f + kInk.g * 0.7f),
                static_cast<uint8_t>(tint.b * 0.3f + kInk.b * 0.7f)};
  for (int i = 0; i < 3; ++i)
    arc(c, steps[i][0], steps[i][1], deg - spread + 360.f, deg + spread + 360.f, col(mix, fade * gains[i]));
}

// Keep the whole notice inside the circular glass. At y=28, the right side of
// a 480 px canvas is outside the physical display's circle, so the old top-edge
// placement clipped most of the text even though the sprite coordinates were
// valid. This safe-area rectangle also bounds the dirty-region restore/push.
face::Rect brainToastRect() { return {190, 64, 391, 130}; }

void drawBrainToast(LGFX_Sprite& c, int brain) {
  if (brain < 0 || brain >= kBrainCount) return;
  const Brain& b = kBrains[brain];
  c.loadFont(vlw_cjk_title_mid);
  c.setTextSize(0.62f);
  const int text_w = c.textWidth(b.name);
  const int w = text_w + 30 > 192 ? 192 : text_w + 30;
  const int x = kCx + 150 - w;
  const int y = 72, h = 46;
  c.fillRoundRect(x, y, w, h, 23, rgb(12, 12, 14));
  c.drawRoundRect(x, y, w, h, 23, col(b, 0.78f));
  c.setTextDatum(textdatum_t::middle_center);
  c.setTextColor(col(b, 1.f));
  c.drawString(b.name, x + w / 2, y + h / 2);
  c.unloadFont();
}

// ---------------------------------------------------------------- voice light
bool voiceLightBegin() {
  if (g_light) return true;
  const size_t n = static_cast<size_t>(kLx1 - kLx0 + 1) * (kLy1 - kLy0 + 1);
#if defined(ARDUINO)
  g_light = static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
  g_light = static_cast<uint8_t*>(malloc(n));
#endif
  if (!g_light) return false;
  uint8_t* a = g_light;
  for (int y = kLy0; y <= kLy1; ++y) {
    for (int x = kLx0; x <= kLx1; ++x, ++a) {
      const float dx = x - 239.5f, dy = y - 239.5f;
      const float r = sqrtf(dx * dx + dy * dy);
      const float ang = atan2f(dy, dx) * 57.29578f;  // 90 = 6 o'clock
      const float t = fabsf(ang - 90.f) / 58.f;
      if (t >= 1.f || r < 140.f || r > 233.f) { *a = 0; continue; }
      const float aw = (1.f - t * t) * (1.f - t * t);
      float u = clamp01((r - 140.f) / (227.f - 140.f));
      u = u * u * (0.35f + 0.65f * u);                 // pools toward the glass edge
      const float v = clamp01((233.f - r) / 7.f);      // soft edge at the glass
      *a = static_cast<uint8_t>(255.f * aw * u * v);
    }
  }
  return true;
}

face::Rect voiceLightRect() { return {kLx0, kLy0, kLx1, kLy1}; }

void drawVoiceLight(float level, const Brain& tint) {
  if (!g_light || level <= 0.004f) return;
  level = clamp01(level);
  // a little warm white in the core so it reads as light, not paint
  const float k = 1.05f * level;
  face::addLight(voiceLightRect(), g_light, (tint.r * 0.85f + 38.f) * k, (tint.g * 0.85f + 34.f) * k,
                 (tint.b * 0.85f + 28.f) * k);
}

// ---------------------------------------------------------------- settings
namespace {
void draw_name(LGFX_Sprite& c, const Brain& b, int x, int y, float k, float s) {
  c.setTextDatum(textdatum_t::middle_center);
  c.setTextColor(col(b, k));
  const char* sp = strchr(b.name, ' ');
  // Long Latin names ("DeepSeek Harness") wrap to two 42 px lines so they stay
  // inside the visible glass (r <= 230). Short names stay at 60 px.
  if (sp && sp[1]) {
    char first[24];
    const size_t n = static_cast<size_t>(sp - b.name);
    if (n == 0 || n >= sizeof(first)) {
      c.loadFont(vlw_cjk_title_mid);
      c.setTextSize(s);
      c.drawString(b.name, x, y);
    } else {
      memcpy(first, b.name, n);
      first[n] = 0;
      c.loadFont(vlw_cjk_title_mid);
      c.setTextSize(s);
      c.drawString(first, x, y - 28);
      c.drawString(sp + 1, x, y + 28);
    }
  } else {
    c.loadFont(vlw_cjk_title);
    c.setTextSize(s);
    c.drawString(b.name, x, y);
  }
  c.setTextSize(1);
  c.unloadFont();
}

void draw_brain_screen(LGFX_Sprite& c, const SettingsView& v, float k, float off) {
  if (k <= 0.01f) return;
  const Brain& br = (v.brain >= 0 && v.brain < kBrainCount) ? kBrains[v.brain] : kNoBrain;
  // little eyes: the character, small, glancing the way you swipe
  const int ey = static_cast<int>(kEyesY + off);
  const int gx = static_cast<int>(v.glance * 9.f);
  for (int s : {-1, 1})
    c.fillSmoothRoundRect(kCx + s * 21 - 7 + gx, ey - 17, 14, 34, 7, col(kInk, k));
  // name: slides sideways on a brain change
  const float e = ease_out(v.swap);
  const float ns = v.name.scale(), nd = v.name.dim();
  const int ny = static_cast<int>(kNameY + off);
  if (e < 1.f && v.prev_brain >= 0 && v.prev_brain < kBrainCount && v.prev_brain != v.brain)
    draw_name(c, kBrains[v.prev_brain], static_cast<int>(kCx - v.swap_dir * kSwapX * e), ny, k * (1.f - e) * nd, ns);
  draw_name(c, br, static_cast<int>(kCx + v.swap_dir * kSwapX * (1.f - e)), ny, k * (e < 1.f ? e : 1.f) * nd, ns);
  // position marks: one row, the active one longer; colour lives in the name
  const int my = static_cast<int>(kMarksY + off);
  int x = kCx - marks_width() / 2;
  for (int i = 0; i < kBrainCount; ++i) {
    const bool on = i == v.brain;
    const float ps = v.marks[i].scale();
    const int w = static_cast<int>((on ? kMarkOn : kMarkOff) * ps);
    const int bx = x + ((on ? kMarkOn : kMarkOff) - w) / 2;
    c.fillSmoothRoundRect(bx, my - kMarkH / 2, w, kMarkH, kMarkH / 2, col(on ? kInk : kInk3, k * v.marks[i].dim()));
    x += (on ? kMarkOn : kMarkOff) + kMarkGap;
  }
  // volume row: speaker + level; tap or swipe up to adjust
  const float rs = v.vol_row.scale(), rd = v.vol_row.dim();
  char num[8];
  snprintf(num, sizeof(num), "%d", v.volume_pct);
  c.loadFont(vlw_num_small);
  const int tw = c.textWidth(num);
  const int gw = 26, gap = 8;
  const int x0 = kCx - (gw + gap + tw) / 2;
  const int vy = static_cast<int>(kVolRowY + off);
  drawSpeaker(c, x0 + gw / 2 + 2, vy, 0.8f * rs, col(kInk2, k * rd));
  c.setTextDatum(textdatum_t::middle_left);
  c.setTextColor(col(kInk2, k * rd));
  c.drawString(num, x0 + gw + gap, vy + 1);
  c.unloadFont();
}

void draw_volume_screen(LGFX_Sprite& c, const SettingsView& v, float k, float off, float sweep) {
  if (k <= 0.01f) return;
  const float vol = clamp01(v.volume);
  const float r_out = kRingR + kRingW / 2, r_in = kRingR - kRingW / 2;
  const int oy = static_cast<int>(off);
  // ring track (the ring does not slide: it belongs to the glass edge)
  arc(c, r_in, r_out, kArc0, kArc0 + kArcSpan, col(kTrack, k));
  float sx, sy, ex, ey;
  polar(kArc0, kRingR, &sx, &sy);
  polar(kArc0 + kArcSpan, kRingR, &ex, &ey);
  c.fillSmoothCircle(static_cast<int>(ex), static_cast<int>(ey), static_cast<int>(kRingW / 2), col(kTrack, k));
  const float a_end = kArc0 + kArcSpan * vol * (0.25f + 0.75f * sweep);
  const uint16_t fill = col(kInk, k);
  if (vol > 0.001f) arc(c, r_in, r_out, kArc0, a_end, fill);
  c.fillSmoothCircle(static_cast<int>(sx), static_cast<int>(sy), static_cast<int>(kRingW / 2),
                     vol > 0.001f ? fill : col(kTrack, k));
  float kx, ky;
  polar(a_end, kRingR, &kx, &ky);
  const float kr = 10.f * v.knob.scale() * (v.knob.down ? 1.15f : 1.f);
  c.fillSmoothCircle(static_cast<int>(kx), static_cast<int>(ky), static_cast<int>(kr + 4), TFT_BLACK);
  c.fillSmoothCircle(static_cast<int>(kx), static_cast<int>(ky), static_cast<int>(kr), col(kInk, k * v.knob.dim()));
  // speaker + numeral
  drawSpeaker(c, kCx, kSpeakerY + oy, 1.05f, col(kInk2, k));
  char num[8];
  snprintf(num, sizeof(num), "%d", v.volume_pct);
  // Keep this frequently redrawn, animated value on M5GFX's built-in font.
  // The large VLW font previously crashed in PointerWrapper::read while the
  // volume screen was animating (captured C152 core: draw_volume_screen ->
  // VLWfont::drawChar -> PointerWrapper::read). The native 7-segment font
  // avoids that flash-backed variable-length read path and suits a number.
  c.setFont(&fonts::Font7);
  c.setTextSize(2);
  c.setTextDatum(textdatum_t::middle_center);
  c.setTextColor(col(kInk, k));
  c.drawString(num, kCx, kNumBase + oy);
  c.setTextSize(1);
  c.setFont(&fonts::Font0);
}
}  // namespace

void drawSettings(LGFX_Sprite& c, const SettingsView& v) {
  const float open = ease_out(v.open);
  const float pos = clamp01(v.pos);
  const float pe = pos * pos * (3.f - 2.f * pos);
  c.fillScreen(TFT_BLACK);
  const float rise = (1.f - open) * kRise;
  // hand-off: the outgoing screen is gone before the incoming one is fully in,
  // so the two never read as one layered screen
  const float kb = clamp01(1.f - pe / 0.6f), kv = clamp01((pe - 0.4f) / 0.6f);
  draw_volume_screen(c, v, open * kv, rise + kSlide * (1.f - pe), open * pe);
  draw_brain_screen(c, v, open * kb, rise - kSlide * pe);
  drawBattery(c, v.battery, v.charging, kBatteryY, open);
}

int settingsHit(int x, int y, int sub) {
  const int dx = x - kCx, dy = y - kCy;
  const int r2 = dx * dx + dy * dy;
  if (sub == 1) {
    if (r2 >= 178 * 178) {
      float vv;
      return volumeFromPoint(x, y, &vv) ? kHitRing : kHitNone;
    }
    return kHitBlank;
  }
  // marks: the row is split into equal 44 px slices so each target is wide enough
  if (abs(y - kMarksY) <= 18) {
    const int row_w = kBrainCount * 44;
    const int rel = x - (kCx - row_w / 2);
    if (rel >= 0 && rel < row_w) return kHitDot0 + rel / 44;
  }
  if (abs(y - kNameY) <= 52 && abs(dx) <= 160) return kHitName;
  if (abs(y - kVolRowY) <= 24 && abs(dx) <= 60) return kHitVolRow;
  return kHitBlank;
}

bool volumeFromPoint(int x, int y, float* out) {
  float a = atan2f(static_cast<float>(y - kCy), static_cast<float>(x - kCx)) * 57.29578f;  // -180..180, cw from 3 o'clock
  if (a < 0) a += 360.f;
  float rel = a - kArc0;
  if (rel < 0) rel += 360.f;
  if (rel > kArcSpan) {
    // in the bottom gap: snap to the nearer end within 20 deg, else reject
    if (rel < kArcSpan + 20.f) rel = kArcSpan;
    else if (rel > 340.f) rel = 0.f;
    else return false;
  }
  *out = rel / kArcSpan;
  return true;
}

// ---------------------------------------------------------------- face overlays
void voiceOverlayFn(const face::Rect& eye_area, bool full, void* ctx) {
  auto* vc = static_cast<VoiceCompose*>(ctx);
  LGFX_Sprite& c = *vc->canvas;
  vc->count = 0;
  auto add = [&](const face::Rect& r) {
    if (!full && vc->count < 4) vc->rects[vc->count++] = r;
  };
  const VoiceOverlay& n = vc->now;
  const VoiceOverlay& d = vc->drawn;
  // The bottom of the dial is one composite (voice light, glyph, battery): when
  // any part changes it is restored and redrawn together, light first.
  const face::Rect bottom = face::rectUnion(face::rectUnion(voiceLightRect(), glyphRect()), batteryRect());
  const bool changed = n.battery != d.battery || n.charging != d.charging || n.glyph != d.glyph ||
                       n.brain != d.brain || fabsf(n.light - d.light) > 0.004f ||
                       fabsf(n.battery_fade - d.battery_fade) > 0.01f;
  if (full || changed || face::rectOverlap(eye_area, bottom)) {
    face::restore(bottom);
    const Brain& b = (n.brain >= 0 && n.brain < kBrainCount) ? kBrains[n.brain] : kNoBrain;
    drawVoiceLight(n.light, b);
    if (n.glyph == 1) drawMicOff(c, kCx, kGlyphY);
    else if (n.glyph == 2) drawWifiOff(c, kCx, kGlyphY);
    drawBattery(c, n.battery, n.charging, kBatteryY, n.battery_fade);
    add(bottom);
  }
  if (full || n.toast_brain != d.toast_brain) {
    const face::Rect toast = brainToastRect();
    face::restore(toast);
    drawBrainToast(c, n.toast_brain);
    add(toast);
  }
  const bool active = n.ripple_t < 1.f, was = d.ripple_t < 1.f;
  if (active || was) {
    face::Rect rr = rippleRect(n.ripple_deg);
    if (was) rr = face::rectUnion(rr, rippleRect(d.ripple_deg));
    face::restore(rr);
    if (active) {
      const Brain& b = (n.brain >= 0 && n.brain < kBrainCount) ? kBrains[n.brain] : kNoBrain;
      drawRipple(c, n.ripple_deg, n.ripple_t, b);
    }
    add(rr);
  }
  vc->drawn = n;
}

}  // namespace ui
