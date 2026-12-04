// C152 face: tunable parameters.
//
// Technique credit: the "eyes as signed-distance capsules painted on a virtual
// 3D sphere" idea, the spring-driven pose, the blink/saccade rhythm and the
// speech bounce follow the GrokBot face by Greg Stengel
// (https://github.com/thegregstengel/thegrokbot, firmware/main/ui/face/).
// That repository publishes no license, so no source was copied; this is an
// independent C++ implementation for M5GFX. Numeric feel values below were
// chosen to match the reference behaviour.
#pragma once
#include <cstdint>

namespace face {

// ---- Screen / sphere (CO5300 480x480 round AMOLED) -------------------------
constexpr int   kW = 480;
constexpr int   kH = 480;
constexpr float kSphereCx = 239.5f;
constexpr float kSphereCy = 239.5f;
constexpr float kSphereR  = 238.0f;

// ---- Eye geometry, in radians on the sphere ---------------------------------
constexpr float kEyeSep   = 0.275f;  // half distance between eye centres
constexpr float kEyeHalfW = 0.114f;  // capsule half width  (~27 px at rest)
constexpr float kEyeHalfH = 0.222f;  // capsule half height (~52 px at rest)
constexpr float kGlowReach = 0.13f;  // halo distance beyond the eye edge

// Rest pose: a gentle 3/4 view so the sphere reads as 3D.
constexpr float kRestYaw   = 0.05f;
constexpr float kRestPitch = 0.05f;
constexpr float kRestRoll  = 0.03f;

// ---- Springs (stiffness, damping); slightly under-damped = playful settle --
struct SpringK { float k; float d; };
constexpr SpringK kGazeSpring   {95.0f, 14.5f};
constexpr SpringK kRollSpring   {85.0f, 14.0f};
constexpr SpringK kSepSpring    {110.0f, 17.0f};
constexpr SpringK kShapeSpring  {130.0f, 18.0f};
constexpr SpringK kOpenSpring   {140.0f, 20.0f};
constexpr SpringK kLidSpring    {100.0f, 16.5f};
constexpr SpringK kGlowSpring   {90.0f, 16.0f};
constexpr SpringK kBounceSpring {140.0f, 17.0f};
constexpr SpringK kBrightSpring {60.0f, 14.0f};
// Press feedback: fast press-in (~80 ms), springy release with overshoot.
constexpr SpringK kPressInSpring  {900.0f, 60.0f};
constexpr SpringK kPressOutSpring {420.0f, 17.0f};
constexpr float   kPressScale = 0.94f;
constexpr float   kPressDim   = 0.82f;

// ---- Blink ------------------------------------------------------------------
constexpr float kBlinkGapMin   = 2.4f;   // s
constexpr float kBlinkGapRange = 3.6f;   // s (gap = min + rand*range)
constexpr float kBlinkDurMin   = 0.15f;  // s
constexpr float kBlinkDurRange = 0.05f;  // s
constexpr float kDoubleBlinkP  = 0.18f;
constexpr float kBlinkCloseFrac = 0.40f; // fast close, slower reopen
constexpr float kBlinkDepth    = 0.90f;  // open *= (1 - depth) at the bottom

// ---- Micro-saccades ---------------------------------------------------------
constexpr float kSaccadeGapMin = 1.8f, kSaccadeGapRange = 2.6f;
constexpr float kSaccadeYaw = 0.28f, kSaccadePitch = 0.14f;   // full span
constexpr float kThinkGapMin = 0.9f, kThinkGapRange = 1.4f;

// ---- Voice reaction ----------------------------------------------------------
constexpr float kEnergyRate      = 20.0f;   // 1/s smoothing toward input energy
constexpr float kSpeakStretchH   = 0.20f;   // eye_h *= 1 + e*k
constexpr float kSpeakSquashW    = 0.06f;   // eye_w *= 1 - e*k
constexpr float kSpeakBobHz      = 7.5f;    // rad/s of the syllable bob
constexpr float kSpeakBobPx      = 2.4f;
constexpr float kSpeakLiftPx     = 10.5f;   // lift with energy (px)
constexpr float kListenStretchH  = 0.08f;   // listening: eyes perk up with mic level

// ---- Colour -------------------------------------------------------------------
constexpr uint8_t kEyeR = 255, kEyeG = 249, kEyeB = 240;  // warm white

// ---- Performance --------------------------------------------------------------
// Render at half resolution (2x2 blocks) when the previous frames were slow.
constexpr uint32_t kHalfResAboveUs = 18000;
constexpr uint32_t kFullResBelowUs = 9000;

}  // namespace face
