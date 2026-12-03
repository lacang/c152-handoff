#pragma once

#include <M5GFX.h>
#include <cmath>
#include <cstdint>

// Organic monochrome character animation adapted from the supplied
// mantou_m5 sketch. The caller owns the screen-sized canvas and controls the
// pose from the voice state machine.
class MantouAnimation {
 public:
  enum class Pose : uint8_t { Idle, Listening, Thinking, Speaking, Error };

  void begin(int width, int height, uint32_t now) {
    width_ = width > 64 ? width : 468;
    height_ = height > 64 ? height : 468;
    scale_ = kFit * static_cast<float>(width_) / 470.0f;
    unit_ = kFit * static_cast<float>(width_) / 85.0f;
    ellipse_a_ = 43.0f * unit_;
    ellipse_b_ = 39.0f * unit_;
    for (uint8_t i = 0; i < kPointCount; ++i) {
      const float angle = kTwoPi * i / kPointCount;
      cos_[i] = cosf(angle);
      sin_[i] = sinf(angle);
    }
    for (int eye = 0; eye < 2; ++eye) {
      for (int part = 0; part < 5; ++part) {
        eyes_[eye][part].set(600.0f, 49.0f, kPose[0][eye][part]);
      }
    }
    gaze_x_.set(300.0f, 34.6f, 0.0f);
    gaze_y_.set(300.0f, 34.6f, 0.0f);
    body_x_.set(300.0f, 34.6f, 0.0f);
    body_scale_.set(300.0f, 18.0f, 1.0f);
    shape_mix_.set(600.0f, 49.0f, 0.0f);
    jelly_.set(170.0f, 6.0f, 0.0f);
    random_state_ = now ? now : 0xC152A11u;
    last_update_ = now;
    blink_started_ = now - kBlinkMs;
    next_blink_ = now + random_between(1700, 3400);
    setPose(Pose::Idle, now);
    initialized_ = true;
  }

  void setPose(Pose pose, uint32_t now) {
    if (pose_ == pose && initialized_) return;
    pose_ = pose;
    mode_started_ = now;
    next_gaze_ = now + 500;
    const uint8_t pose_index = static_cast<uint8_t>(pose);
    for (int eye = 0; eye < 2; ++eye) {
      for (int part = 0; part < 5; ++part) {
        eyes_[eye][part].target = kPose[pose_index][eye][part];
      }
    }
    gaze_x_.target = gaze_y_.target = body_x_.target = 0.0f;
    shape_mix_.target = pose == Pose::Idle ? 0.0f : 1.0f;
    body_scale_.target = 1.0f;
    body_scale_.c = 18.0f;
    happy_kicked_ = false;
  }

  void draw(M5Canvas& canvas, uint32_t now) {
    if (!initialized_) begin(canvas.width(), canvas.height(), now);
    const uint32_t elapsed = now - last_update_;
    last_update_ = now;
    float dt = static_cast<float>(elapsed) / 1000.0f;
    if (dt > 0.05f) dt = 0.05f;

    update_gaze(now);
    if (pose_ == Pose::Speaking && !happy_kicked_ && now - mode_started_ > 250) {
      jelly_.v = 2.6f;
      happy_kicked_ = true;
    }
    if (static_cast<int32_t>(now - next_blink_) >= 0) {
      blink_started_ = now;
      next_blink_ = now + (next_random(5) == 0 ? 300 : random_between(1500, 4000));
    }

    for (int eye = 0; eye < 2; ++eye) {
      for (int part = 0; part < 5; ++part) eyes_[eye][part].step(dt);
    }
    gaze_x_.step(dt);
    gaze_y_.step(dt);
    body_x_.step(dt);
    body_scale_.step(dt);
    shape_mix_.step(dt);
    jelly_.step(dt);

    float blink_y = 1.0f;
    const uint32_t blink_elapsed = now - blink_started_;
    if (blink_elapsed < kBlinkMs) {
      blink_y = 1.0f - 0.88f * sinf(kPi * blink_elapsed / kBlinkMs);
    }
    const float sx = 1.0f + jelly_.x;
    const float sy = 1.0f - jelly_.x;
    const float size = body_scale_.x;
    const float cx = width_ * 0.5f + body_x_.x * unit_;
    const float cy = height_ * 0.5f;

    canvas.fillScreen(TFT_WHITE);
    drawBody(canvas, cx, cy, size * sx, size * sy, clamp(shape_mix_.x, 0.0f, 1.0f));
    drawEyes(canvas, cx, cy, size, sx, sy, blink_y);
  }

 private:
  struct Spring {
    float x = 0, v = 0, target = 0, k = 0, c = 0;
    void set(float stiffness, float damping, float initial) {
      k = stiffness; c = damping; x = target = initial; v = 0;
    }
    void step(float dt) {
      const float acceleration = k * (target - x) - c * v;
      v += acceleration * dt;
      x += v * dt;
    }
  };

  enum EyePart : uint8_t { X, Y, Length, EyeWidth, Angle };
  static constexpr uint8_t kPointCount = 64;
  static constexpr float kFit = 0.78f;
  static constexpr float kPi = 3.14159265358979323846f;
  static constexpr float kTwoPi = 6.28318530717958647692f;
  static constexpr float kRad = kPi / 180.0f;
  static constexpr uint32_t kBlinkMs = 240;
  static constexpr uint8_t kRadii[kPointCount] = {
      234,235,237,237,237,236,235,232,229,226,222,219,216,214,212,212,
      211,213,215,217,220,225,229,232,236,239,241,242,241,240,239,235,
      232,228,224,221,217,214,212,209,207,207,206,206,207,207,209,210,
      211,212,212,213,213,214,215,216,217,217,219,222,224,227,229,232};
  static constexpr float kPose[5][2][5] = {
      {{8.0f,-11.5f,23.4f,10.0f,113.0f},{27.0f,-16.5f,23.5f,6.8f,114.0f}},
      {{-13.0f,5.4f,22.0f,18.5f,0.0f},{13.0f,5.4f,22.0f,18.5f,0.0f}},
      {{-12.8f,5.4f,35.0f,17.3f,90.0f},{12.2f,5.4f,35.7f,16.0f,90.0f}},
      {{-12.5f,2.5f,22.5f,16.0f,0.0f},{12.5f,2.7f,22.5f,16.0f,0.0f}},
      {{-13.0f,5.4f,16.8f,16.0f,90.0f},{13.0f,5.3f,16.6f,15.9f,90.0f}},
  };

  static int roundToInt(float value) { return static_cast<int>(floorf(value + 0.5f)); }
  static float clamp(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
  }
  uint32_t next_random(uint32_t limit) {
    random_state_ ^= random_state_ << 13;
    random_state_ ^= random_state_ >> 17;
    random_state_ ^= random_state_ << 5;
    return limit ? random_state_ % limit : 0;
  }
  uint32_t random_between(uint32_t low, uint32_t high) {
    return low + next_random(high - low);
  }

  void update_gaze(uint32_t now) {
    if ((pose_ == Pose::Thinking || pose_ == Pose::Listening || pose_ == Pose::Idle) &&
        static_cast<int32_t>(now - next_gaze_) >= 0) {
      static constexpr float thinking[][2] = {
          {0,0},{0,0},{-10.8f,-14},{11,-11},{0,-16},{-8,-8},{8,-8}};
      static constexpr float listening[][2] = {
          {-19,2},{18,2},{-6,16},{-13,-16},{12,-20},{0,0}};
      static constexpr float idle[][2] = {{0,0},{-2,1},{1,-2},{2,1},{-1,-1}};
      if (pose_ == Pose::Thinking) {
        const uint32_t index = next_random(7);
        gaze_x_.target = thinking[index][0];
        gaze_y_.target = thinking[index][1];
        next_gaze_ = now + random_between(600, 1300);
        body_x_.target = 0.4f * gaze_x_.target;
      } else if (pose_ == Pose::Listening) {
        const uint32_t index = next_random(6);
        gaze_x_.target = listening[index][0];
        gaze_y_.target = listening[index][1];
        next_gaze_ = now + random_between(500, 1100);
        body_x_.target = 0.0f;
      } else {
        const uint32_t index = next_random(5);
        gaze_x_.target = idle[index][0];
        gaze_y_.target = idle[index][1];
        next_gaze_ = now + random_between(1500, 3000);
        body_x_.target = 0.0f;
      }
    }
  }

  void drawBody(M5Canvas& canvas, float cx, float cy, float sx, float sy, float mix) {
    // A 64-triangle software polygon at 25 fps starved the shared audio/UI
    // loop on the ESP32. The source silhouette is close to an ellipse; use
    // M5GFX's optimized primitive and keep the organic idle motion in the
    // scale springs. This keeps each frame bounded and predictable.
    (void)mix;
    canvas.fillEllipse(roundToInt(cx), roundToInt(cy),
                       roundToInt(ellipse_a_ * sx),
                       roundToInt(ellipse_b_ * sy), TFT_BLACK);
  }

  void fillCapsule(M5Canvas& canvas, float x0, float y0, float x1, float y1, float radius) {
    const float dx = x1 - x0, dy = y1 - y0;
    const float length = sqrtf(dx*dx + dy*dy);
    const int r = roundToInt(radius) > 1 ? roundToInt(radius) : 1;
    if (length > 0.01f) {
      const float nx = -dy / length * radius, ny = dx / length * radius;
      canvas.fillTriangle(roundToInt(x0+nx),roundToInt(y0+ny),roundToInt(x1+nx),roundToInt(y1+ny),roundToInt(x1-nx),roundToInt(y1-ny),TFT_WHITE);
      canvas.fillTriangle(roundToInt(x0+nx),roundToInt(y0+ny),roundToInt(x1-nx),roundToInt(y1-ny),roundToInt(x0-nx),roundToInt(y0-ny),TFT_WHITE);
    }
    canvas.fillCircle(roundToInt(x0), roundToInt(y0), r, TFT_WHITE);
    canvas.fillCircle(roundToInt(x1), roundToInt(y1), r, TFT_WHITE);
  }

  void drawPill(M5Canvas& canvas, float x, float y, float length, float width,
                float angle, float fx, float fy) {
    const float radius = width * 0.5f;
    const float half = fmaxf(length - width, 0.0f) * 0.5f;
    const float ca = cosf(angle), sa = sinf(angle);
    float vx[18], vy[18];
    for (int k = 0; k < 9; ++k) {
      const float t = -kPi * 0.5f + k * (kPi / 8.0f);
      const float ct = cosf(t), st = sinf(t);
      float lx = half + radius * ct, ly = radius * st;
      vx[k] = (lx * ca + ly * sa) * fx;
      vy[k] = (-lx * sa + ly * ca) * fy;
      lx = -half - radius * ct;
      vx[9+k] = (lx * ca - ly * sa) * fx;
      vy[9+k] = (-lx * sa - ly * ca) * fy;
    }
    for (int k = 0; k < 18; ++k) {
      const int n = (k + 1) % 18;
      canvas.fillTriangle(roundToInt(x),roundToInt(y),roundToInt(x+vx[k]),roundToInt(y+vy[k]),roundToInt(x+vx[n]),roundToInt(y+vy[n]),TFT_WHITE);
    }
  }

  void drawArc(M5Canvas& canvas, float x, float y, float size, float fx, float fy) {
    const float arc_radius = 6.5f * unit_ * size;
    const float stroke = 3.6f * unit_ * size;
    const float leg = 1.5f * unit_ * size;
    const float cy = y + 3.0f * unit_ * size;
    float px = x - arc_radius * fx, py = cy + leg * fy;
    fillCapsule(canvas, px, py, x - arc_radius * fx, cy, stroke);
    float lx = x - arc_radius * fx, ly = cy;
    for (int k = 1; k <= 6; ++k) {
      const float t = kPi + k * (kPi / 6.0f);
      const float nx = x + arc_radius * cosf(t) * fx;
      const float ny = cy + arc_radius * sinf(t) * fy;
      fillCapsule(canvas, lx, ly, nx, ny, stroke);
      lx = nx; ly = ny;
    }
    fillCapsule(canvas, lx, ly, lx, ly + leg * fy, stroke);
  }

  void drawEyes(M5Canvas& canvas, float cx, float cy, float size,
                float sx, float sy, float blink_y) {
    for (int eye = 0; eye < 2; ++eye) {
      const float ux = eyes_[eye][X].x + gaze_x_.x;
      const float uy = eyes_[eye][Y].x + gaze_y_.x;
      const float ex = cx + ux * unit_ * size * sx;
      const float ey = cy + uy * unit_ * size * sy;
      float edge_scale = 1.0f;
      if (pose_ != Pose::Idle) {
        edge_scale = 1.0f - 0.22f * clamp((fabsf(ux) / 42.5f - 0.35f) / 0.30f, 0.0f, 1.0f);
      }
      if (pose_ == Pose::Speaking) {
        drawArc(canvas, ex, ey, size, edge_scale * sx, blink_y * sy);
      } else {
        const float angle = (eyes_[eye][Angle].x +
            (pose_ == Pose::Thinking ? gaze_x_.x : 0.0f)) * kRad;
        drawPill(canvas, ex, ey, eyes_[eye][Length].x * unit_ * size * sy,
                 eyes_[eye][EyeWidth].x * unit_ * size * sx,
                 angle, edge_scale, blink_y);
      }
    }
  }

  int width_ = 468, height_ = 468;
  float scale_ = 0, unit_ = 0, ellipse_a_ = 0, ellipse_b_ = 0;
  float cos_[kPointCount] = {}, sin_[kPointCount] = {};
  Spring eyes_[2][5];
  Spring gaze_x_, gaze_y_, body_x_, body_scale_, shape_mix_, jelly_;
  Pose pose_ = Pose::Idle;
  uint32_t random_state_ = 1, last_update_ = 0, mode_started_ = 0;
  uint32_t next_gaze_ = 0, next_blink_ = 0, blink_started_ = 0;
  bool initialized_ = false, happy_kicked_ = false;
};

// Out-of-class definitions are required by the project's C++11 toolchain when
// these constexpr arrays are read by index.
constexpr uint8_t MantouAnimation::kRadii[MantouAnimation::kPointCount];
constexpr float MantouAnimation::kPose[5][2][5];
