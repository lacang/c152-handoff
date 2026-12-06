#include <M5GFX.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <numeric>

#include "../../src/face/face.h"
#include "../../src/face/face_sdf.cpp"

namespace {
class SimulatorDisplay final : public lgfx::LGFX_Device {
 public:
  SimulatorDisplay() {
    auto config = panel_.config();
    config.memory_width = 480;
    config.panel_width = 480;
    config.memory_height = 480;
    config.panel_height = 480;
    config.offset_rotation = 0;
    panel_.config(config);
    panel_.setWindowTitle("C152 Face 480x480");
    panel_.setScaling(1, 1);
    setPanel(&panel_);
  }
 private:
  lgfx::Panel_sdl panel_;
};

SimulatorDisplay display;
LGFX_Sprite canvas(&display);
uint32_t last_frame_ms = 0;
uint32_t last_stats_ms = 0;
uint32_t frame_count = 0;
std::array<uint32_t, 160> render_samples{};
uint32_t mode_started_ms = 0;
face::State current_state = face::State::Idle;
uint8_t next_state = 0;
}

void setup() {
  display.init();
  display.setRotation(0);
  canvas.setColorDepth(16);
  canvas.createSprite(480, 480);
  if (canvas.getBuffer() == nullptr || !face::begin(&canvas)) {
    std::fprintf(stderr, "sim init failed: %s\n", face::initError());
    return;
  }
  face::forceHalfRes(-1);
  last_frame_ms = last_stats_ms = mode_started_ms = lgfx::millis();
  std::fprintf(stderr, "C152 face SDL sim ready: 480x480, keys 1..9 states, h toggles half/full\n");
}

void loop() {
  const uint32_t now = lgfx::millis();
  if (now - mode_started_ms >= 5000) {
    mode_started_ms = now;
    next_state = (next_state + 1) % 9;
    current_state = static_cast<face::State>(next_state);
    face::setState(current_state);
    face::invalidate();
  }

  if (now - last_frame_ms < 33) return;
  last_frame_ms = now;
  bool full = false;
  face::update(now, &full);
  if (frame_count < render_samples.size()) render_samples[frame_count] = face::lastRenderUs();
  ++frame_count;
  canvas.pushSprite(0, 0);

  if (now - last_stats_ms >= 5000) {
    const uint32_t period = now - last_stats_ms;
    std::sort(render_samples.begin(), render_samples.begin() + frame_count);
    const uint32_t p50 = frame_count ? render_samples[frame_count / 2] : 0;
    const uint32_t p95 = frame_count ? render_samples[(frame_count * 95) / 100] : 0;
    std::fprintf(stderr, "SIM_PERF fps=%lu render_p50_us=%lu render_p95_us=%lu half=%u state=%u\n",
                 static_cast<unsigned long>(frame_count * 1000 / period),
                 static_cast<unsigned long>(p50), static_cast<unsigned long>(p95),
                 face::halfRes() ? 1 : 0, static_cast<unsigned>(current_state));
    frame_count = 0;
    render_samples.fill(0);
    last_stats_ms = now;
  }
}
