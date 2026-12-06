#pragma once

enum class TouchGesture : unsigned char { Tap, HorizontalSwipe, VerticalSwipe, Ignore };

constexpr int touch_magnitude(int value) { return value < 0 ? -value : value; }

// Keep tap and swipe regions contiguous: previously 21–31 px motion was
// neither a tap nor a swipe, making small circular-screen controls unreliable.
inline TouchGesture classify_touch(int dx, int dy) {
  const int ax = touch_magnitude(dx);
  const int ay = touch_magnitude(dy);
  // The small round panel makes a 48 px threshold unnecessarily difficult to
  // reach with a short thumb swipe. Preserve a small jitter band for taps,
  // then accept a clearly dominant axis from 30 px upward.
  if (ax >= 30 && ax * 10 >= ay * 11) return TouchGesture::HorizontalSwipe;
  if (ay >= 30 && ay * 10 >= ax * 11) return TouchGesture::VerticalSwipe;
  if (ax <= 18 && ay <= 18) return TouchGesture::Tap;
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
