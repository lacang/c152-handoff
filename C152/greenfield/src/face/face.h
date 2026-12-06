// C152 face module: 3D spherical SDF pill eyes for M5GFX (RGB565 canvas).
// See face_params.h for credits and tunables.
#pragma once
#include <cstddef>
#include <cstdint>

#include <M5GFX.h>

namespace face {

enum class State : uint8_t {
  Idle, Listening, Thinking, Speaking, Happy, Sleepy, Concerned, Mute, Disconnected
};

struct Rect {
  int x0, y0, x1, y1;  // inclusive; empty when x1 < x0
  bool empty() const { return x1 < x0 || y1 < y0; }
  int w() const { return x1 - x0 + 1; }
  int h() const { return y1 - y0 + 1; }
};
Rect rectUnion(const Rect& a, const Rect& b);
bool rectOverlap(const Rect& a, const Rect& b);

// canvas: a 480x480 16-bit M5Canvas/LGFX_Sprite. Allocates a 460 KB PSRAM
// background buffer.
bool begin(LGFX_Sprite* canvas);

// energy 0..255 (mic level while listening, playback level while speaking);
// nudges -127..127 shift the gaze.
void setState(State s, uint8_t energy = 0, int8_t yaw_nudge = 0, int8_t pitch_nudge = 0);
State state();
// Glow/rim tint for the active brain (8-bit channels). Eyes stay warm white.
void setTint(uint8_t r, uint8_t g, uint8_t b);
// Soft rim light baked into the background (0 = off). Cheap: re-baked only on change.
void setRim(float amount);
// Press feedback for the face (mic toggle): true on press-down, false on release.
void setPressed(bool pressed);

// Advance physics to now_ms and draw the eyes into the canvas.
// Returns the area that must be pushed to the panel. `full` is set when the
// whole screen changed (background re-bake / invalidate()).
// `overlay` (optional) runs after the old eyes were erased and before the new
// eyes are drawn; it receives the union of old+new eye boxes so overlays that
// intersect it (or changed) can restore their area and redraw. Eyes are drawn
// on top of overlays.
using OverlayFn = void (*)(const Rect& eye_area, bool full, void* ctx);
Rect update(uint32_t now_ms, bool* full, OverlayFn overlay = nullptr, void* ctx = nullptr);
// Last update's minimal eye damage windows (at most one per eye). These avoid
// restoring and transferring the empty gap between the eyes every frame.
size_t lastDirtyRects(Rect* out, size_t capacity);
// Copy the background into the whole canvas and redraw the eyes next update().
void invalidate();
// Restore an area of the canvas from the background (for overlays).
void restore(const Rect& r);
// Why begin() returned false ("ok" after success). For DEVLOG.
const char* initError();
// True after a successful begin().
bool ready();
// Additive light into the canvas: alpha is r.w()*r.h() bytes (row-major),
// k* = colour at alpha 255. Dithered like the eyes.
void addLight(const Rect& r, const uint8_t* alpha, float kr, float kg, float kb);

// Diagnostics: last eye render time and whether half-res mode is active.
uint32_t lastRenderUs();
bool halfRes();
void forceHalfRes(int mode);  // -1 auto, 0 full, 1 half

}  // namespace face
