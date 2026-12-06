// C152 face renderer: SDF capsule eyes on a virtual sphere, spring physics.
// Independent implementation; technique credit in face_params.h.
#include "face.h"
#include "face_params.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_timer.h>
static inline uint32_t now_us() { return static_cast<uint32_t>(esp_timer_get_time()); }
#else
#include <chrono>
static inline uint32_t now_us() {
  using namespace std::chrono;
  return static_cast<uint32_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}
#endif

namespace face {
#ifdef FACE_COUNT_OPS
uint32_t g_ops_uv = 0, g_ops_sdf = 0;
#define FACE_OP(c) (++(c))
#else
#define FACE_OP(c) ((void)0)
#endif
namespace {

// ---------------------------------------------------------------- math utils
inline float clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float sstep(float a, float b, float x) {
  float t = clamp((x - a) / (b - a), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}
// atan for |x| <= 1 (max err ~1e-5), extended by symmetry.
inline float fast_atan(float x) {
  bool inv = false;
  float ax = x < 0 ? -x : x;
  if (ax > 1.f) { ax = 1.f / ax; inv = true; }
  float x2 = ax * ax;
  float r = ax * (0.9998660f + x2 * (-0.3302995f + x2 * (0.1801410f + x2 * (-0.0851330f + x2 * 0.0208351f))));
  if (inv) r = 1.5707963f - r;
  return x < 0 ? -r : r;
}
inline float fast_atan2(float y, float x) {  // only used with x > 0 (front hemisphere)
  return fast_atan(y / x);
}
// Polynomial smooth maximum of two distances (lid/cheek cuts).
inline float smax(float a, float b, float k) {
  float h = clamp(0.5f + 0.5f * (b - a) / k, 0.f, 1.f);
  return a + (b - a) * h + k * h * (1.f - h);
}

struct Spring {
  float x = 0, v = 0;
  void set(float a) { x = a; v = 0; }
  void step(float target, const SpringK& c, float dt) {
    // semi-implicit Euler, sub-stepped for stiff springs
    int n = dt > 0.012f ? 3 : 1;
    float h = dt / n;
    for (int i = 0; i < n; ++i) {
      v += ((target - x) * c.k - v * c.d) * h;
      x += v * h;
    }
  }
};

struct Pose {
  float yaw, pitch, roll;
  float sep, hw, hh, rscale;
  float open, arch, top_lid, bottom_lid, brow;
  float glow, dy, bright;
};

// --------------------------------------------------------------- module state
LGFX_Sprite* g_canvas = nullptr;
uint16_t* g_bg = nullptr;          // background (sphere + rim), panel byte order
uint16_t* g_fb = nullptr;          // canvas buffer
State g_state = State::Idle;
uint8_t g_energy_in = 0;
int8_t g_yaw_nudge = 0, g_pitch_nudge = 0;
float g_energy = 0;
uint8_t g_tint[3] = {255, 168, 98};
float g_rim_target = 0, g_rim_baked = -1;
uint8_t g_rim_tint_baked[3] = {0, 0, 0};
bool g_need_full = true;
bool g_pressed = false;
Spring g_press;  // 0 = rest, 1 = fully pressed

Spring s_yaw, s_pitch, s_roll, s_sep, s_hw, s_hh, s_rs, s_open, s_arch, s_top, s_bot, s_brow,
    s_glow, s_dy, s_bright;
Rect g_prev_left = {0, 0, -1, -1}, g_prev_right = {0, 0, -1, -1};
Rect g_dirty_parts[2] = {{0, 0, -1, -1}, {0, 0, -1, -1}};
size_t g_dirty_count = 0;
uint32_t g_last_ms = 0, g_t0_ms = 0;
bool g_started = false;

// blink / saccade timers (seconds since start)
uint32_t g_rng = 0xC152F00Du;
float rnd() { g_rng = g_rng * 1103515245u + 12345u; return ((g_rng >> 9) & 0x7FFF) / 32767.f; }
float g_blink_at = 3.0f, g_blink_len = 0.16f;
bool g_blink_twice = false;
float g_sacc_at = 2.0f, g_sacc_yaw = 0, g_sacc_pitch = 0;

uint32_t g_render_us = 0, g_avg_us = 0;
bool g_half = false;
int g_force_half = -1;

const uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

inline uint16_t pack(float r, float g, float b, int x, int y) {
  float d = (kBayer[y & 3][x & 3] + 0.5f) * (1.f / 16.f) - 0.5f;
  int ri = static_cast<int>(r + d * 8.f), gi = static_cast<int>(g + d * 4.f), bi = static_cast<int>(b + d * 8.f);
  ri = ri < 0 ? 0 : (ri > 255 ? 255 : ri);
  gi = gi < 0 ? 0 : (gi > 255 ? 255 : gi);
  bi = bi < 0 ? 0 : (bi > 255 ? 255 : bi);
  uint16_t c = static_cast<uint16_t>(((ri & 0xF8) << 8) | ((gi & 0xFC) << 3) | (bi >> 3));
  return static_cast<uint16_t>((c >> 8) | (c << 8));  // sprite memory is big-endian RGB565
}
inline void unpack(uint16_t c, float& r, float& g, float& b) {
  c = static_cast<uint16_t>((c >> 8) | (c << 8));
  r = static_cast<float>((c >> 8) & 0xF8);
  g = static_cast<float>((c >> 3) & 0xFC);
  b = static_cast<float>((c << 3) & 0xF8);
}

// Rotation: head frame -> screen frame. M = Ry(yaw) * Rx(pitch) * Rz(roll).
struct Mat3 { float m[9]; };
Mat3 head_to_screen(float yaw, float pitch, float roll) {
  float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch), cr = cosf(roll), sr = sinf(roll);
  // Rz
  float z[9] = {cr, -sr, 0, sr, cr, 0, 0, 0, 1};
  // Rx (positive pitch looks up: +y tilts toward viewer)
  float xr[9] = {1, 0, 0, 0, cp, sp, 0, -sp, cp};
  // Ry (positive yaw looks right)
  float yr[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy};
  float t[9], o[9];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      t[i * 3 + j] = xr[i * 3 + 0] * z[0 * 3 + j] + xr[i * 3 + 1] * z[1 * 3 + j] + xr[i * 3 + 2] * z[2 * 3 + j];
    }
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      o[i * 3 + j] = yr[i * 3 + 0] * t[0 * 3 + j] + yr[i * 3 + 1] * t[1 * 3 + j] + yr[i * 3 + 2] * t[2 * 3 + j];
    }
  Mat3 M;
  memcpy(M.m, o, sizeof(o));
  return M;
}
Mat3 transpose(const Mat3& a) {
  Mat3 t;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) t.m[i * 3 + j] = a.m[j * 3 + i];
  return t;
}

// Signed distance (radians) from head-frame angles (u right, v up) to one eye.
float eye_distance(float u, float v, float side, const Pose& p) {
  const float sc = side > 0 ? p.rscale : 1.f;
  const float hw = p.hw * sc;
  const float hh = p.hh * sc * clamp(p.open, 0.06f, 1.6f);
  const float x = u - side * p.sep;
  const float y = v;
  if (fabsf(x) > hw * 1.6f + kGlowReach || fabsf(y) > hh + kGlowReach + 0.02f) return 1.f;

  // vertical capsule; when squashed flatter than wide (blink/closed) it becomes
  // a horizontal stadium so a closed eye reads as a soft line, not a dot
  float d;
  if (hh >= hw) {
    float yy = fabsf(y) - (hh - hw);
    if (yy < 0) yy = 0;
    d = sqrtf(x * x + yy * yy) - hw;
  } else {
    float xx = fabsf(x) - (hw - hh);
    if (xx < 0) xx = 0;
    d = sqrtf(xx * xx + y * y) - hh;
  }

  // happy ^ arch: thick arc of a circle centred below the eye
  if (p.arch > 0.01f) {
    const float ar = hw * 1.2f, thick = hw * 0.44f, cyo = -ar * 0.5f;
    const float px = fabsf(x), py = y - cyo;
    // arc limited to +-62 deg from vertical; rounded ends
    const float sa = 0.883f, ca = 0.469f;
    float da;
    if (ca * px <= sa * py) da = fabsf(sqrtf(px * px + py * py) - ar) - thick;
    else {
      float ex = px - ar * sa, ey = py - ar * ca;
      da = sqrtf(ex * ex + ey * ey) - thick;
    }
    d += (da - d) * p.arch;
  }
  // upper lid (sleepy / concerned brow tilt)
  if (p.top_lid > 0.01f || fabsf(p.brow) > 0.01f) {
    float lid_y = hh * (1.1f - 1.6f * p.top_lid) - p.brow * (x * side) * 0.55f;
    d = smax(d, y - lid_y, 0.032f);
  }
  // lower cheek (amused/happy squint)
  if (p.bottom_lid > 0.01f) {
    float nx = x / (hw + 1e-3f);
    float by = -hh * (1.12f - 1.4f * p.bottom_lid) + 0.22f * hh * (1.f - nx * nx) * p.bottom_lid;
    d = smax(d, by - y, 0.036f);
  }
  return d;
}

Rect eye_box(const Mat3& M, float side, const Pose& p) {
  const float sc = side > 0 ? p.rscale : 1.f;
  const float pu = p.hw * sc * 1.45f + 0.07f;
  const float pv = p.hh * sc * clamp(p.open, 0.25f, 1.6f) + 0.07f;
  const float cu = side * p.sep;
  int x0 = kW, y0 = kH, x1 = -1, y1 = -1;
  for (int iu = -1; iu <= 1; ++iu)
    for (int iv = -1; iv <= 1; ++iv) {
      float u = cu + iu * pu, v = iv * pv;
      float cv = cosf(v);
      float hx = sinf(u) * cv, hy = sinf(v), hz = cosf(u) * cv;
      float sx = M.m[0] * hx + M.m[1] * hy + M.m[2] * hz;
      float sy = M.m[3] * hx + M.m[4] * hy + M.m[5] * hz;
      float sz = M.m[6] * hx + M.m[7] * hy + M.m[8] * hz;
      if (sz < -0.05f) continue;
      int X = static_cast<int>(kSphereCx + sx * kSphereR + 0.5f);
      int Y = static_cast<int>(kSphereCy + p.dy - sy * kSphereR + 0.5f);
      if (X < x0) x0 = X;
      if (X > x1) x1 = X;
      if (Y < y0) y0 = Y;
      if (Y > y1) y1 = Y;
    }
  if (x1 < 0) return {0, 0, -1, -1};
  const int m = 16;
  Rect r{x0 - m, y0 - m, x1 + m, y1 + m};
  if (r.x0 < 0) r.x0 = 0;
  if (r.y0 < 0) r.y0 = 0;
  if (r.x1 >= kW) r.x1 = kW - 1;
  if (r.y1 >= kH) r.y1 = kH - 1;
  return r;
}

// Screen pixel -> head-frame angles (u right, v up) and sphere depth sz.
inline bool pixel_to_uv(const Mat3& Mi, const Pose& p, float x, float y, float& u, float& v, float& sz) {
  FACE_OP(g_ops_uv);
  const float inv_r = 1.f / kSphereR;
  float sx = (x - kSphereCx) * inv_r;
  float sy = (kSphereCy + p.dy - y) * inv_r;
  float r2 = sx * sx + sy * sy;
  if (r2 >= 0.995f) return false;
  sz = sqrtf(1.f - r2);
  float hx = Mi.m[0] * sx + Mi.m[1] * sy + Mi.m[2] * sz;
  float hy = Mi.m[3] * sx + Mi.m[4] * sy + Mi.m[5] * sz;
  float hz = Mi.m[6] * sx + Mi.m[7] * sy + Mi.m[8] * sz;
  if (hz <= 0.08f) return false;
  // M is orthonormal, so hx² + hz² = 1 - hy². This removes one square root
  // from every exact span anchor without changing the spherical projection.
  const float horizontal = sqrtf(fmaxf(0.f, 1.f - hy * hy));
  v = fast_atan2(hy, horizontal);
  u = fast_atan2(hx, hz);
  return true;
}

// Colour one pixel from its angles; returns false when it keeps the background.
inline bool shade_uv(float u, float v, float sz, float side, const Pose& p, uint16_t under, float& outr,
                     float& outg, float& outb) {
  FACE_OP(g_ops_sdf);
  float d = eye_distance(u, v, side, p);
  if (d >= kGlowReach) return false;
  float aa = 1.35f / kSphereR / (sz > 0.25f ? sz : 0.25f);
  float a = 1.f - sstep(-aa, aa, d);
  float halo = 0;
  if (p.glow > 0.01f && d > 0) {
    float g = 1.f - d * (1.f / kGlowReach);
    halo = g * g * g * 0.24f * p.glow;
  }
  if (a <= 0.002f && halo <= 0.002f) return false;
  float br, bgc, bb;
  unpack(under, br, bgc, bb);
  // eyes: warm white, slightly darker toward the sphere edge and the eye bottom
  float k = p.bright * (0.90f + 0.10f * sz) * (0.94f + 0.06f * clamp(0.5f + v * 3.f, 0.f, 1.f));
  // dimmed eyes cool off like a filament (warmer, not greyer)
  const float kg = k < 1.f ? k * (0.86f + 0.14f * k) : k;
  const float kb = k < 1.f ? k * (0.66f + 0.34f * k) : k;
  outr = br * (1 - a) + kEyeR * k * a + halo * g_tint[0];
  outg = bgc * (1 - a) + kEyeG * kg * a + halo * g_tint[1];
  outb = bb * (1 - a) + kEyeB * kb * a + halo * g_tint[2];
  return true;
}

// Full resolution: the sphere mapping is evaluated exactly every kSpan pixels
// per row and interpolated in between (the mapping is smooth at this scale),
// so the per-pixel cost is one capsule SDF plus blending. Half resolution
// shades 2x2 blocks for slow frames.
constexpr int kSpan = 16;
void render_eye(const Mat3& Mi, float side, const Rect& box, const Pose& p, bool half) {
  if (box.empty()) return;
  const int st = half ? 2 : 1;  // sample step; half-res writes 2x2 blocks
  const int bx0 = half ? (box.x0 & ~1) : box.x0, by0 = half ? (box.y0 & ~1) : box.y0;
  const float lim = (side > 0 ? p.rscale : 1.f) * p.hw * 1.6f + kGlowReach;
  const float vertical_scale = side > 0 ? p.rscale : 1.f;
  const float vertical_limit = p.hh * vertical_scale * clamp(p.open, 0.06f, 1.6f) +
                               kGlowReach + 0.02f;
  // Mapping curvature over a 16 px span is below this guard even at the
  // largest supported roll. Cull whole spans before the per-sample SDF work.
  constexpr float kVerticalSpanGuard = 0.018f;
  for (int y = by0; y <= box.y1; y += st) {
    uint16_t* row = g_fb + y * kW;
    uint16_t* row2 = (half && y + 1 < kH) ? row + kW : nullptr;
    const float fy = y + (half ? 0.5f : 0.f);
    float u0 = 0.f, v0 = 0.f, z0 = 0.f;
    bool ok0 = pixel_to_uv(Mi, p, static_cast<float>(bx0), fy, u0, v0, z0);
    for (int xs = bx0; xs <= box.x1; xs += kSpan) {
      const int xe = (xs + kSpan <= box.x1) ? xs + kSpan : box.x1 + 1;
      float u1, v1, z1;
      const bool ok1 = pixel_to_uv(Mi, p, static_cast<float>(xe), fy, u1, v1, z1);
      const float ex0 = u0 - side * p.sep, ex1 = u1 - side * p.sep;
      // whole span beyond this eye's glow on one side: skip
      const bool outside_horizontal = ok0 && ok1 &&
          ((ex0 > lim && ex1 > lim) || (ex0 < -lim && ex1 < -lim));
      const bool outside_vertical = ok0 && ok1 &&
          ((v0 > vertical_limit + kVerticalSpanGuard && v1 > vertical_limit + kVerticalSpanGuard) ||
           (v0 < -vertical_limit - kVerticalSpanGuard && v1 < -vertical_limit - kVerticalSpanGuard));
      if (!outside_horizontal && !outside_vertical) {
        const float inv = 1.f / (xe - xs);
        const float sample_x_offset = half ? 0.5f : 0.f;
        float u = u0 + (u1 - u0) * (sample_x_offset * inv);
        float v = v0 + (v1 - v0) * (sample_x_offset * inv);
        float sz = z0 + (z1 - z0) * (sample_x_offset * inv);
        const float du = (u1 - u0) * inv * st;
        const float dv = (v1 - v0) * inv * st;
        const float dz = (z1 - z0) * inv * st;
        for (int x = xs; x < xe; x += st) {
          float r, g, b;
          if (!(ok0 && ok1) && !pixel_to_uv(Mi, p, x + sample_x_offset, fy, u, v, sz)) {
            u += du; v += dv; sz += dz;
            continue;
          }
          if (!shade_uv(u, v, sz, side, p, row[x], r, g, b)) {
            u += du; v += dv; sz += dz;
            continue;
          }
          row[x] = pack(r, g, b, x, y);
          if (half) {
            if (x + 1 < kW) row[x + 1] = pack(r, g, b, x + 1, y);
            if (row2) {
              row2[x] = pack(r, g, b, x, y + 1);
              if (x + 1 < kW) row2[x + 1] = pack(r, g, b, x + 1, y + 1);
            }
          }
          u += du; v += dv; sz += dz;
        }
      }
      u0 = u1; v0 = v1; z0 = z1; ok0 = ok1;
    }
  }
}

// Background: near-black obsidian sphere with a soft key light, plus an
// optional tinted rim light. Only the rim band is recomputed on rim changes.
void bake_background(bool rim_only) {
  const float lx = -0.42f, ly = 0.52f, lz = 0.74f;
  const float rim = g_rim_target;
  for (int y = 0; y < kH; ++y) {
    float sy = (kSphereCy - y) / kSphereR;
    uint16_t* row = g_bg + y * kW;
    for (int x = 0; x < kW; ++x) {
      float sx = (x - kSphereCx) / kSphereR;
      float r2 = sx * sx + sy * sy;
      if (rim_only && r2 < 0.62f) continue;
      if (r2 >= 1.f) { row[x] = 0; continue; }
      float sz = sqrtf(1.f - r2);
      float ndl = clamp(lx * sx + ly * sy + lz * sz, 0.f, 1.f);
      float n2 = ndl * ndl, n4 = n2 * n2;
      float edge = (1.f - sz);
      float base = 1.5f + 9.f * n4 * n2 + 5.5f * edge * edge;
      float rr = base * 1.08f, gg = base, bb = base * 0.88f;  // warm obsidian
      if (rim > 0.01f) {
        float rd = sqrtf(r2);
        float band = sstep(0.80f, 0.985f, rd) * (1.f - sstep(0.985f, 1.0f, rd));
        float k = band * band * 0.55f * rim;
        rr += g_tint[0] * k; gg += g_tint[1] * k; bb += g_tint[2] * k;
      }
      row[x] = pack(rr, gg, bb, x, y);
    }
  }
  g_rim_baked = rim;
  memcpy(g_rim_tint_baked, g_tint, 3);
}

Pose target_for(State s) {
  Pose p{kRestYaw, kRestPitch, kRestRoll, kEyeSep, kEyeHalfW, kEyeHalfH, 1.f,
         1.f, 0.f, 0.f, 0.f, 0.f, 0.40f, 0.f, 1.f};
  switch (s) {
    case State::Listening:
      p.yaw = 0.f; p.pitch = 0.06f; p.roll = 0.f; p.open = 1.06f; p.glow = 0.65f; break;
    case State::Thinking:
      p.yaw = 0.36f; p.pitch = 0.32f; p.roll = 0.22f; p.open = 0.88f; p.rscale = 0.94f; p.glow = 0.45f; break;
    case State::Speaking:
      p.yaw = 0.05f; p.pitch = 0.09f; p.roll = 0.05f; p.glow = 0.72f; break;
    case State::Happy:
      p.yaw = 0.06f; p.pitch = 0.14f; p.roll = 0.06f; p.hw = 0.135f; p.hh = 0.21f; p.sep = 0.285f;
      p.arch = 1.f; p.glow = 0.72f; break;
    case State::Sleepy:
      p.yaw = 0.16f; p.pitch = 0.12f; p.roll = 0.22f; p.top_lid = 0.74f; p.glow = 0.12f; break;
    case State::Concerned:
      p.yaw = -0.12f; p.pitch = 0.06f; p.roll = -0.05f; p.top_lid = 0.28f; p.brow = 0.72f; p.glow = 0.22f; break;
    case State::Mute:
      // A crossed-microphone glyph already communicates mute. Keep the eyes
      // relaxed and visible instead of drawing two horizontal closed-eye bars.
      p.yaw = 0.08f; p.pitch = -0.04f; p.roll = 0.02f; p.open = 0.76f; p.glow = 0.0f; p.bright = 0.72f; break;
    case State::Disconnected:
      // dim, half-closed, looking down and away: waiting, not dead
      p.yaw = 0.f; p.pitch = -0.17f; p.roll = 0.f; p.open = 0.78f; p.glow = 0.0f; p.bright = 0.66f; break;
    case State::Idle:
    default: break;
  }
  return p;
}

void init_springs(const Pose& p) {
  s_yaw.set(p.yaw); s_pitch.set(p.pitch); s_roll.set(p.roll); s_sep.set(p.sep); s_hw.set(p.hw);
  s_hh.set(p.hh); s_rs.set(p.rscale); s_open.set(p.open); s_arch.set(p.arch); s_top.set(p.top_lid);
  s_bot.set(p.bottom_lid); s_brow.set(p.brow); s_glow.set(p.glow); s_dy.set(p.dy); s_bright.set(p.bright);
}

float blink_factor(float t) {
  if (g_state == State::Happy || g_state == State::Sleepy) return 1.f;
  if (t >= g_blink_at + g_blink_len) {
    if (g_blink_twice) {
      g_blink_twice = false;
      g_blink_at = t + 0.14f;
      g_blink_len = 0.14f;
    } else {
      g_blink_at = t + kBlinkGapMin + rnd() * kBlinkGapRange;
      g_blink_len = kBlinkDurMin + rnd() * kBlinkDurRange;
      g_blink_twice = rnd() < kDoubleBlinkP;
    }
    return 1.f;
  }
  if (t < g_blink_at) return 1.f;
  float u = (t - g_blink_at) / g_blink_len;
  float c = u < kBlinkCloseFrac ? u / kBlinkCloseFrac : 1.f - (u - kBlinkCloseFrac) / (1.f - kBlinkCloseFrac);
  c = c * c * (3.f - 2.f * c);
  return 1.f - kBlinkDepth * c;
}

void update_saccade(float t) {
  if (g_state != State::Idle && g_state != State::Thinking) {
    g_sacc_yaw = g_sacc_pitch = 0;
    return;
  }
  if (t < g_sacc_at) return;
  if (g_state == State::Idle) {
    g_sacc_yaw = (rnd() - 0.5f) * kSaccadeYaw;
    g_sacc_pitch = (rnd() - 0.5f) * kSaccadePitch;
    g_sacc_at = t + kSaccadeGapMin + rnd() * kSaccadeGapRange;
  } else {
    g_sacc_yaw = (rnd() - 0.35f) * 0.32f;
    g_sacc_pitch = (rnd() - 0.25f) * 0.16f;
    g_sacc_at = t + kThinkGapMin + rnd() * kThinkGapRange;
  }
}

}  // namespace

Rect rectUnion(const Rect& a, const Rect& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  return {a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1,
          a.y1 > b.y1 ? a.y1 : b.y1};
}
size_t lastDirtyRects(Rect* out, size_t capacity) {
  if (!out || capacity == 0) return g_dirty_count;
  const size_t count = g_dirty_count < capacity ? g_dirty_count : capacity;
  for (size_t i = 0; i < count; ++i) out[i] = g_dirty_parts[i];
  return g_dirty_count;
}
bool rectOverlap(const Rect& a, const Rect& b) {
  return !a.empty() && !b.empty() && a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1;
}

static char g_init_error[64] = "not_started";
const char* initError() { return g_init_error; }
bool ready() { return g_fb && g_bg; }

bool begin(LGFX_Sprite* canvas) {
  g_canvas = canvas;
  g_fb = nullptr;
  if (!canvas) { snprintf(g_init_error, sizeof g_init_error, "canvas_null"); return false; }
  // The face renders into a fixed 480x480 RGB565 design canvas; the caller
  // centres that canvas on whatever panel size the board reports.
  if (canvas->width() != kW || canvas->height() != kH) {
    snprintf(g_init_error, sizeof g_init_error, "canvas_size_%dx%d", static_cast<int>(canvas->width()),
             static_cast<int>(canvas->height()));
    return false;
  }
  if (canvas->getColorDepth() != 16) {
    snprintf(g_init_error, sizeof g_init_error, "canvas_depth_%d", static_cast<int>(canvas->getColorDepth()));
    return false;
  }
  g_fb = static_cast<uint16_t*>(canvas->getBuffer());
  if (!g_fb) { snprintf(g_init_error, sizeof g_init_error, "canvas_buffer_null"); return false; }
  const size_t bytes = kW * kH * sizeof(uint16_t);
  if (!g_bg) {
#if defined(ESP_PLATFORM)
    g_bg = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    g_bg = static_cast<uint16_t*>(malloc(bytes));
#endif
  }
  if (!g_bg) {
#if defined(ESP_PLATFORM)
    snprintf(g_init_error, sizeof g_init_error, "bg_alloc_%u_largest_psram_%u", static_cast<unsigned>(bytes),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
#else
    snprintf(g_init_error, sizeof g_init_error, "bg_alloc_%u", static_cast<unsigned>(bytes));
#endif
    g_fb = nullptr;
    return false;
  }
  snprintf(g_init_error, sizeof g_init_error, "ok");
  init_springs(target_for(State::Idle));
  bake_background(false);
  g_need_full = true;
  return true;
}

void setState(State s, uint8_t energy, int8_t yaw_nudge, int8_t pitch_nudge) {
  g_state = s;
  g_energy_in = energy;
  g_yaw_nudge = yaw_nudge;
  g_pitch_nudge = pitch_nudge;
}
State state() { return g_state; }
void setTint(uint8_t r, uint8_t g, uint8_t b) { g_tint[0] = r; g_tint[1] = g; g_tint[2] = b; }
void setRim(float amount) { g_rim_target = clamp(amount, 0.f, 1.f); }
void setPressed(bool pressed) { g_pressed = pressed; }
void invalidate() { g_need_full = true; }
uint32_t lastRenderUs() { return g_render_us; }
bool halfRes() { return g_half; }
void forceHalfRes(int mode) { g_force_half = mode; }

void restore(const Rect& r) {
  if (!g_bg || !g_fb || r.empty()) return;
  for (int y = r.y0; y <= r.y1; ++y)
    memcpy(g_fb + y * kW + r.x0, g_bg + y * kW + r.x0, r.w() * sizeof(uint16_t));
}

void addLight(const Rect& r, const uint8_t* alpha, float kr, float kg, float kb) {
  if (!g_fb || r.empty() || !alpha) return;
  const float s = 1.f / 255.f;
  kr *= s; kg *= s; kb *= s;
  const uint8_t* a = alpha;
  for (int y = r.y0; y <= r.y1; ++y) {
    uint16_t* row = g_fb + y * kW;
    for (int x = r.x0; x <= r.x1; ++x, ++a) {
      if (*a == 0) continue;
      float rr, gg, bb;
      unpack(row[x], rr, gg, bb);
      const float k = *a;
      row[x] = pack(rr + kr * k, gg + kg * k, bb + kb * k, x, y);
    }
  }
}

Rect update(uint32_t now_ms, bool* full, OverlayFn overlay, void* ctx) {
  if (full) *full = false;
  if (!g_bg || !g_fb) return {0, 0, -1, -1};
  if (!g_started) { g_started = true; g_t0_ms = g_last_ms = now_ms; }
  float dt = (now_ms - g_last_ms) / 1000.f;
  g_last_ms = now_ms;
  if (dt <= 0.f || dt > 0.1f) dt = 0.04f;
  const float t = (now_ms - g_t0_ms) / 1000.f;

  // background re-bake when the rim or the brain tint changes
  bool rebake = fabsf(g_rim_baked - g_rim_target) > 0.02f ||
                (g_rim_target > 0.01f && memcmp(g_rim_tint_baked, g_tint, 3) != 0);
  if (rebake) { bake_background(true); g_need_full = true; }

  update_saccade(t);
  float e_in = g_energy_in / 255.f;
  g_energy += (e_in - g_energy) * (1.f - expf(-dt * kEnergyRate));
  const float e = g_energy;

  Pose tg = target_for(g_state);
  tg.yaw += g_sacc_yaw + g_yaw_nudge / 127.f * 0.35f;
  tg.pitch += g_sacc_pitch + g_pitch_nudge / 127.f * 0.20f;
  switch (g_state) {
    case State::Disconnected:
      // slow look left and right: searching for the network
      tg.yaw += sinf(t * 1.25f) * 0.20f;
      break;
    case State::Speaking:
      tg.hh *= 1.f + e * kSpeakStretchH;
      tg.hw *= 1.f - e * kSpeakSquashW;
      tg.glow = clamp(0.55f + e * 0.45f, 0.f, 1.f);
      tg.dy = sinf(t * kSpeakBobHz) * kSpeakBobPx - e * kSpeakLiftPx;
      tg.roll += sinf(t * 3.1f) * 0.05f * (0.4f + e);
      break;
    case State::Listening:
      tg.glow = 0.58f + 0.16f * sinf(t * 2.8f) + 0.2f * e;
      tg.hh *= 1.f + e * kListenStretchH;
      break;
    case State::Sleepy:
    case State::Mute:
      tg.dy = sinf(t * 1.4f) * 2.5f;  // slow breathing
      break;
    default:
      if (e > 0.04f) { tg.hh *= 1.f + e * 0.14f; tg.dy -= e * 6.5f; }
      break;
  }

  s_yaw.step(tg.yaw, kGazeSpring, dt);
  s_pitch.step(tg.pitch, kGazeSpring, dt);
  s_roll.step(tg.roll, kRollSpring, dt);
  s_sep.step(tg.sep, kSepSpring, dt);
  s_hw.step(tg.hw, kShapeSpring, dt);
  s_hh.step(tg.hh, kShapeSpring, dt);
  s_rs.step(tg.rscale, kSepSpring, dt);
  s_open.step(tg.open, kOpenSpring, dt);
  s_arch.step(tg.arch, kShapeSpring, dt);
  s_top.step(tg.top_lid, kLidSpring, dt);
  s_bot.step(tg.bottom_lid, kLidSpring, dt);
  s_brow.step(tg.brow, kLidSpring, dt);
  s_glow.step(tg.glow, kGlowSpring, dt);
  s_dy.step(tg.dy, kBounceSpring, dt);
  s_bright.step(tg.bright, kBrightSpring, dt);
  g_press.step(g_pressed ? 1.f : 0.f, g_pressed ? kPressInSpring : kPressOutSpring, dt);

  const float press = g_press.x;  // may overshoot below 0 on release (springy)
  const float pscale = 1.f - (1.f - kPressScale) * press;
  const float pdim = 1.f - (1.f - kPressDim) * clamp(press, 0.f, 1.f);

  Pose cur;
  cur.yaw = s_yaw.x; cur.pitch = s_pitch.x; cur.roll = s_roll.x;
  cur.sep = s_sep.x * (0.97f + 0.03f * pscale);
  cur.hw = s_hw.x * pscale; cur.hh = s_hh.x * pscale; cur.rscale = s_rs.x;
  cur.open = s_open.x * blink_factor(t);
  cur.arch = clamp(s_arch.x, 0.f, 1.f);
  cur.top_lid = clamp(s_top.x, 0.f, 1.f);
  cur.bottom_lid = clamp(s_bot.x, 0.f, 1.f);
  cur.brow = clamp(s_brow.x, -1.f, 1.f);
  cur.glow = clamp(s_glow.x, 0.f, 1.f);
  cur.dy = s_dy.x;
  cur.bright = clamp(s_bright.x, 0.f, 1.2f) * pdim;

  const uint32_t t0 = now_us();
  const Mat3 M = head_to_screen(cur.yaw, cur.pitch, cur.roll);
  const Mat3 Mi = transpose(M);
  const Rect bl = eye_box(M, -1.f, cur);
  const Rect br = eye_box(M, 1.f, cur);
  const Rect now_box = rectUnion(bl, br);
  Rect dirty;
  bool was_full = false;
  if (g_need_full) {
    memcpy(g_fb, g_bg, kW * kH * sizeof(uint16_t));
    dirty = {0, 0, kW - 1, kH - 1};
    g_dirty_parts[0] = dirty;
    g_dirty_parts[1] = {0, 0, -1, -1};
    g_dirty_count = 1;
    was_full = true;
    g_need_full = false;
  } else {
    restore(g_prev_left);
    restore(g_prev_right);
    dirty = rectUnion(rectUnion(g_prev_left, g_prev_right), now_box);
    g_dirty_parts[0] = rectUnion(g_prev_left, bl);
    g_dirty_parts[1] = rectUnion(g_prev_right, br);
    g_dirty_count = 2;
    if (g_dirty_parts[0].empty()) {
      g_dirty_parts[0] = g_dirty_parts[1];
      g_dirty_count = g_dirty_parts[0].empty() ? 0 : 1;
    } else if (g_dirty_parts[1].empty()) {
      g_dirty_count = 1;
    } else if (rectOverlap(g_dirty_parts[0], g_dirty_parts[1])) {
      g_dirty_parts[0] = rectUnion(g_dirty_parts[0], g_dirty_parts[1]);
      g_dirty_count = 1;
    }
  }
  if (full) *full = was_full;
  if (overlay) overlay(dirty, was_full, ctx);
  const bool half = g_force_half >= 0 ? g_force_half == 1 : g_half;
  render_eye(Mi, -1.f, bl, cur, half);
  render_eye(Mi, 1.f, br, cur, half);
  g_prev_left = bl;
  g_prev_right = br;

  g_render_us = now_us() - t0;
  g_avg_us = g_avg_us ? (g_avg_us * 7 + g_render_us) / 8 : g_render_us;
  if (g_force_half < 0) {
    if (!g_half && g_avg_us > kHalfResAboveUs) g_half = true;
    else if (g_half && g_avg_us * 4 < kFullResBelowUs) g_half = false;  // projected full-res cost
  }
  return dirty;
}

}  // namespace face
