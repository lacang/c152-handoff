#pragma once

enum class TouchGesture : unsigned char { Tap, HorizontalSwipe, VerticalSwipe, Ignore };

constexpr int touch_magnitude(int value) { return value < 0 ? -value : value; }

// Keep tap and swipe regions contiguous: previously 21–31 px motion was
// neither a tap nor a swipe, making small circular-screen controls unreliable.
inline TouchGesture classify_touch(int dx, int dy) {
  const int ax = touch_magnitude(dx);
  const int ay = touch_magnitude(dy);
  if (ax >= 48 && ax * 5 >= ay * 6) return TouchGesture::HorizontalSwipe;
  if (ay >= 48 && ay * 5 >= ax * 6) return TouchGesture::VerticalSwipe;
  if (ax <= 32 && ay <= 32) return TouchGesture::Tap;
  return TouchGesture::Ignore;
}

// Menu icon centers are at (+/-78, -78/+74); include the label below each
// icon while keeping neighboring hit areas from overlapping.
inline int app_menu_hit(int x, int y) {
  const int col = x > 0;
  const int row = y > 0;
  const int dx = x - (col ? 78 : -78);
  const int dy = y - (row ? 74 : -78);
  return dx * dx + dy * dy <= 72 * 72 ? row * 2 + col : -1;
}
