// C152 face/UI simulator on M5GFX's Panel_sdl (official PlatformIO_SDL path).
// Renders scripted states through the same face/ui code as the firmware and
// saves PNG frames read back from the simulated 480x480 panel.
#include <M5GFX.h>
#include <SDL.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// unity build of the firmware modules under test
#define FACE_COUNT_OPS 1
#include "../../src/face/face_sdf.cpp"
#include "../../src/ui/ui_kit.cpp"

// Panel size: the real StopWatch (M5GFX 0.3.1 board table) is 468x468 with a
// 6 px X offset; SIM_PANEL=480 reproduces the old assumption.
static int panel_px() { const char* e = getenv("SIM_PANEL"); return e ? atoi(e) : 468; }
class SimDisplay : public lgfx::LGFX_Device {
  lgfx::Panel_sdl panel_;
 public:
  SimDisplay() {
    auto cfg = panel_.config();
    cfg.memory_width = cfg.panel_width = panel_px();
    cfg.memory_height = cfg.panel_height = panel_px();
    panel_.config(cfg);
    panel_.setScaling(1, 1);
    panel_.setWindowTitle("C152 face sim (480x480 CO5300)");
    setPanel(&panel_);
  }
};

static SimDisplay display;
static LGFX_Sprite canvas(&display);
static std::string outdir = "frames";
static uint32_t sim_ms = 0;
static ui::VoiceCompose vc;
static int g_saved = 0;
static int g_ox = 0, g_oy = 0;  // canvas (480) centred on the panel, as in main.cpp

static void push_rects(bool full, const face::Rect& dirty) {
  display.startWrite();
  if (full) {
    canvas.pushSprite(g_ox, g_oy);
  } else {
    auto push = [&](const face::Rect& r) {
      if (r.empty()) return;
      display.setClipRect((r.x0 & ~1) + g_ox, (r.y0 & ~1) + g_oy, ((r.x1 | 1) - (r.x0 & ~1)) + 1, ((r.y1 | 1) - (r.y0 & ~1)) + 1);
      canvas.pushSprite(g_ox, g_oy);
      display.clearClipRect();
    };
    push(dirty);
    for (int i = 0; i < vc.count; ++i) push(vc.rects[i]);
  }
  display.endWrite();
}

static void face_frame() {
  bool full = false;
  face::Rect d = face::update(sim_ms, &full, ui::voiceOverlayFn, &vc);
  push_rects(full, d);
}

static void save(const char* name) {
  size_t len = 0;
  void* png = display.createPng(&len, 0, 0, display.width(), display.height());
  if (!png) { fprintf(stderr, "createPng failed for %s\n", name); return; }
  std::string path = outdir + "/" + name + ".png";
  FILE* f = fopen(path.c_str(), "wb");
  if (f) { fwrite(png, 1, len, f); fclose(f); ++g_saved; }
  free(png);
  printf("saved %s\n", path.c_str());
}

// advance the face for `ms` at 25 fps; voice light follows the level like the firmware
static float g_light = 0.f;
static float light_target(face::State st, uint8_t e) {
  const float lv = e / 255.f;
  switch (st) {
    case face::State::Listening: return 0.30f + 0.70f * lv;
    case face::State::Speaking: return 0.22f + 0.78f * lv;
    case face::State::Thinking: return 0.22f + 0.12f * sinf(sim_ms * 0.0045f);
    default: return 0.f;
  }
}
static void step_light(face::State st, uint8_t e) {
  const float t = light_target(st, e);
  g_light += (t - g_light) * (t > g_light ? 0.55f : 0.22f);  // fast attack, slower release
  if (g_light < 0.004f) g_light = 0;
  vc.now.light = g_light;
  const bool voice = st == face::State::Listening || st == face::State::Speaking || st == face::State::Thinking;
  const float bf = voice && !(vc.now.battery <= 20 || vc.now.charging) ? 0.f : 1.f;
  vc.now.battery_fade += (bf - vc.now.battery_fade) * 0.45f;
  if (fabsf(bf - vc.now.battery_fade) < 0.02f) vc.now.battery_fade = bf;
}
static void run(uint32_t ms, uint8_t energy_base = 0, face::State st = face::State::Idle, bool speak = false) {
  for (uint32_t t = 0; t < ms; t += 40) {
    uint8_t e = energy_base;
    if (speak) {  // syllable-like envelope
      float ph = (sim_ms % 260) / 260.f;
      e = static_cast<uint8_t>(energy_base * (ph < 0.55f ? ph / 0.55f : (1.f - ph) / 0.45f));
    }
    face::setState(st, e);
    step_light(st, e);
    sim_ms += 40;
    face_frame();
  }
}

static void tint(int b) { face::setTint(ui::kBrains[b].r, ui::kBrains[b].g, ui::kBrains[b].b); vc.now.brain = b; }

static ui::SettingsView sv;
static void settings_frame(const char* name) {
  ui::drawSettings(canvas, sv);
  display.startWrite();
  canvas.pushSprite(g_ox, g_oy);
  display.endWrite();
  if (name) save(name);
}
static float ease(float t) { return 1.f - (1.f - t) * (1.f - t) * (1.f - t); }

int user_func(bool* running) {
  display.init();
  display.fillScreen(TFT_BLACK);
  canvas.setColorDepth(16);
  canvas.createSprite(480, 480);
  g_ox = (display.width() - 480) / 2;
  g_oy = (display.height() - 480) / 2;
  printf("panel=%dx%d canvas=480x480 offset=%d,%d\n", (int)display.width(), (int)display.height(), g_ox, g_oy);
  vc.canvas = &canvas;
  if (getenv("SIM_FAIL")) {
    // face init forced to fail: firmware draws the fallback (canvas path, then
    // the no-canvas path straight onto the panel)
    {
      // reproduce the v3-names bug: canvas sized from the panel (468) -> begin() fails
      LGFX_Sprite old(&display);
      old.setColorDepth(16);
      old.createSprite(display.width(), display.height());
      const bool ok = face::begin(&old);
      printf("old_path_canvas=%dx%d face_begin=%d why=%s\n", (int)old.width(), (int)old.height(), ok ? 1 : 0, face::initError());
    }
    const int b[4] = {0, 1, 2, 3};
    const char* n[4] = {"f1_fallback_doubao", "f2_fallback_hermes", "f3_fallback_deepseek", "f4_fallback_codex"};
    for (int i = 0; i < 4; ++i) {
      ui::drawFallback(canvas, 240, 240, b[i], 86, false, 0);
      display.startWrite(); canvas.pushSprite(g_ox, g_oy); display.endWrite();
      save(n[i]);
    }
    ui::drawFallback(canvas, 240, 240, -1, 12, false, 2);
    display.startWrite(); canvas.pushSprite(g_ox, g_oy); display.endWrite();
    save("f5_fallback_disconnected_low");
    ui::drawFallback(display, display.width() / 2, display.height() / 2, 0, 86, true, 1);
    save("f6_fallback_no_canvas_direct_panel");
    fflush(stdout);
    *running = false;
    exit(0);
  }
  if (!face::begin(&canvas)) { fprintf(stderr, "face::begin failed\n"); exit(2); }
  if (!ui::voiceLightBegin()) { fprintf(stderr, "voice light alloc failed\n"); exit(2); }
  vc.now.battery = 86;
  tint(0);

  // ---- idle + blink (first blink is scheduled at t=3.0 s)
  run(1200);
  save("01_idle");
  run(1760);
  for (int i = 0; i < 12; ++i) {   // 20 ms steps through the blink
    sim_ms += 20;
    face::setState(face::State::Idle);
    face_frame();
    char n[32]; snprintf(n, sizeof n, "gif_blink_%02d", i); save(n);
    if (i == 7) save("02_blink");
  }
  run(1500);

  // ---- listening (walkie-talkie / PTT and duplex share this look)
  run(500, 40, face::State::Listening);
  save("03_listening_quiet");
  for (int i = 0; i < 16; ++i) {
    const uint8_t lv = static_cast<uint8_t>(110 + 110 * sinf(i * 0.9f));
    run(40, lv, face::State::Listening);
    char n[32]; snprintf(n, sizeof n, "gif_listen_%02d", i); save(n);
    if (i == 1) save("04_listening_voice");
  }

  // ---- thinking (Hermes): eyes look up and away, light settles to a low breath
  tint(1);
  run(1100, 0, face::State::Thinking);
  save("05_thinking_hermes");

  // ---- speaking: syllable bounce + light follows the speaker level (companion)
  tint(0);
  run(500, 220, face::State::Speaking, true);
  for (int i = 0; i < 16; ++i) {
    run(40, 220, face::State::Speaking, true);
    char n[32]; snprintf(n, sizeof n, "gif_speak_%02d", i); save(n);
    if (i == 3) save("06_speaking");
  }
  run(900, 0, face::State::Idle);

  // ---- mute / disconnected / concerned
  vc.now.glyph = 1;
  run(1000, 0, face::State::Mute);
  save("07_mute");
  vc.now.glyph = 2;
  vc.now.brain = -1;
  face::setTint(ui::kNoBrain.r, ui::kNoBrain.g, ui::kNoBrain.b);
  run(1100, 0, face::State::Disconnected);
  save("08_disconnected");
  vc.now.glyph = 0;
  tint(0);
  run(900, 0, face::State::Concerned);
  save("09_concerned_error");

  // ---- battery variants
  run(800, 0, face::State::Idle);
  vc.now.battery = 12;
  run(200, 0, face::State::Idle);
  save("10_low_battery_12");
  vc.now.battery = 62; vc.now.charging = true;
  run(200, 0, face::State::Idle);
  save("11_charging_62");
  vc.now.battery = 86; vc.now.charging = false;

  // ---- press feedback: KEY A (upper-left) presses the face; KEY B (upper-right) ripple
  face::setPressed(true);
  vc.now.ripple_deg = ui::kBtnADeg;
  for (int i = 0; i < 3; ++i) { vc.now.ripple_t = 0.12f * (i + 1); run(40, 0, face::State::Idle); }
  save("12_press_keyA");
  face::setPressed(false);
  for (int i = 0; i < 3; ++i) { vc.now.ripple_t = 0.48f + 0.15f * i; run(40, 0, face::State::Idle); }
  vc.now.ripple_t = 1.f;
  run(400, 0, face::State::Idle);
  vc.now.ripple_deg = ui::kBtnBDeg;
  vc.now.ripple_t = 0.2f;
  run(40, 0, face::State::Idle);
  save("13_ripple_keyB");
  vc.now.ripple_t = 1.f;
  run(80, 0, face::State::Idle);

  // ---- settings: Brain screen (one per brain)
  sv.battery = 86; sv.volume = 0.8f; sv.volume_pct = 80; sv.open = 1; sv.pos = 0; sv.swap = 1;
  const char* names[4] = {"20_brain_companion", "21_brain_hermes", "22_brain_feiyu", "23_brain_codex"};
  for (int b = 0; b < 4; ++b) { sv.brain = b; sv.prev_brain = b; settings_frame(names[b]); }
  // open from the face (rise + fade)
  sv.brain = 0; sv.prev_brain = 0;
  for (int i = 0; i <= 7; ++i) {
    sv.open = i / 7.f;
    char n[32]; snprintf(n, sizeof n, "gif_open_%02d", i); settings_frame(n);
    if (i == 3) save("24_brain_opening");
  }
  // swipe to the next brain: name slides, little eyes glance
  for (int i = 0; i <= 8; ++i) {
    sv.prev_brain = 0; sv.brain = 1; sv.swap_dir = 1;
    sv.swap = i / 8.f;
    const float g = sinf(3.14159f * sv.swap);
    sv.glance = g;
    char n[32]; snprintf(n, sizeof n, "gif_swap_%02d", i); settings_frame(n);
    if (i == 3) save("25_brain_swipe_mid");
  }
  sv.glance = 0; sv.swap = 1; sv.prev_brain = 1;
  sv.marks[2].down = true; sv.marks[2].x = 1.f;
  settings_frame("26_brain_mark_pressed");
  sv.marks[2].down = false; sv.marks[2].x = 0;
  sv.brain = 0; sv.prev_brain = 0;
  // swipe up: Brain -> Volume
  for (int i = 0; i <= 8; ++i) {
    sv.pos = ease(i / 8.f);
    char n[32]; snprintf(n, sizeof n, "gif_tovol_%02d", i); settings_frame(n);
    if (i == 3) save("27_brain_to_volume_mid");
  }
  sv.pos = 1;
  settings_frame("28_volume_80");
  sv.volume = 0.4f; sv.volume_pct = 40;
  sv.knob.down = true; sv.knob.x = 1.f;
  settings_frame("29_volume_drag_40");
  sv.knob.down = false; sv.knob.x = 0;
  sv.volume = 1.f; sv.volume_pct = 100;
  settings_frame("30_volume_100");
  sv.volume = 0.f; sv.volume_pct = 0;
  settings_frame("31_volume_0");
  sv.volume = 0.8f; sv.volume_pct = 80;
  sv.pos = 0; sv.battery = 9; sv.brain = 3; sv.prev_brain = 3;
  settings_frame("32_brain_low_battery_9");
  sv.battery = 18; sv.charging = true; sv.pos = 1;
  settings_frame("33_volume_charging_18");

  // ---- performance on this host (not the ESP32): average eye render time
  face::setState(face::State::Speaking, 200);
  uint64_t acc = 0; int n = 0;
  face::g_ops_uv = face::g_ops_sdf = 0;
  for (int i = 0; i < 100; ++i) { sim_ms += 40; face_frame(); acc += face::lastRenderUs(); ++n; }
  printf("host_avg_face_us=%llu frames=%d saved=%d uv_per_frame=%u sdf_per_frame=%u\n", (unsigned long long)(acc / n), n, g_saved,
         face::g_ops_uv / n, face::g_ops_sdf / n);
  face::forceHalfRes(1);
  face::g_ops_uv = face::g_ops_sdf = 0; acc = 0;
  for (int i = 0; i < 100; ++i) { sim_ms += 40; face_frame(); acc += face::lastRenderUs(); }
  printf("half_res host_avg_face_us=%llu uv_per_frame=%u sdf_per_frame=%u\n", (unsigned long long)(acc / 100), face::g_ops_uv / 100, face::g_ops_sdf / 100);
  fflush(stdout);
  *running = false;
  exit(0);
  return 0;
}

int main(int argc, char** argv) {
  if (argc > 1) outdir = argv[1];
  return lgfx::Panel_sdl::main(user_func, 0);
}
