#include "fish_animation.h"

#include <cmath>

namespace c152 {
namespace {
constexpr uint16_t kBody = 0x35B6;
constexpr uint16_t kBodyLight = 0x6E7A;
constexpr uint16_t kBodyShade = 0x1A70;
constexpr uint16_t kFin = 0xFD70;
constexpr uint16_t kFinLight = 0xFE18;
constexpr uint16_t kEyeWhite = 0xFFFF;
constexpr uint16_t kEyeDark = 0x0841;
constexpr uint16_t kBubble = 0x9F5F;
}  // namespace

void draw_fish(lgfx::LGFX_Device& display, int center_x, int center_y,
               uint32_t now_ms) {
  const float seconds = static_cast<float>(now_ms) / 1000.0f;
  const int swim = static_cast<int>(std::sin(seconds * 0.8f) * 9.0f);
  const int breathe = static_cast<int>(std::sin(seconds * 1.5f) * 3.0f);
  const float tail_wave = std::sin(seconds * 5.0f) * 17.0f;

  const int x = center_x + swim;
  const int y = center_y + static_cast<int>(std::sin(seconds * 1.2f) * 5.0f);
  const int body_rx = 84;
  const int body_ry = 54 + breathe;

  // Tail and fins sit behind the rounded body.
  display.fillTriangle(x - 66, y, x - 127, y - 28 - static_cast<int>(tail_wave),
                       x - 126, y + 28 + static_cast<int>(tail_wave), kFin);
  display.fillTriangle(x - 8, y - 39, x - 47, y - 71, x + 28, y - 48, kBodyShade);
  display.fillTriangle(x - 20, y + 39, x - 47, y + 67, x + 30, y + 50, kFin);

  // Plump body, soft highlight, and rounded face.
  display.fillEllipse(x, y, body_rx, body_ry, kBody);
  display.fillEllipse(x + 7, y - 15, 58, 24, kBodyLight);
  display.fillEllipse(x + 67, y + 1, 24, 27, kBody);

  // Belly highlight and gill details.
  display.fillEllipse(x + 3, y + 31, 51, 17, kBodyLight);
  display.drawLine(x + 37, y - 19, x + 48, y + 9, kBodyShade);
  display.drawLine(x + 43, y - 17, x + 54, y + 10, kBodyShade);

  // One large, expressive eye. It closes briefly every few seconds.
  const uint32_t blink_phase = now_ms % 4200U;
  if (blink_phase < 150U) {
    display.drawLine(x + 43, y - 15, x + 62, y - 15, kEyeDark);
    display.drawLine(x + 44, y - 14, x + 61, y - 14, kEyeDark);
  } else {
    display.fillCircle(x + 53, y - 15, 13, kEyeWhite);
    display.fillCircle(x + 57, y - 14, 7, kEyeDark);
    display.fillCircle(x + 59, y - 17, 2, kEyeWhite);
  }

  // A small smiling mouth.
  display.drawLine(x + 73, y + 14, x + 83, y + 17, kEyeDark);
  display.drawLine(x + 83, y + 17, x + 89, y + 13, kEyeDark);

  // A few bubbles drift upward without allocating animation objects.
  const int bubble_phase = static_cast<int>((now_ms / 42U) % 48U);
  const int bubble_y = y - 43 - bubble_phase;
  display.drawCircle(x + 92, bubble_y, 5, kBubble);
  display.drawCircle(x + 108, bubble_y + 17, 3, kBubble);
  display.drawCircle(x + 82, bubble_y + 25, 2, kBubble);
}

}  // namespace c152
