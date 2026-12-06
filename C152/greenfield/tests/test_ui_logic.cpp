#include <cassert>

#include "animation_logic.h"
#include "interaction.h"

int main() {
  using Gesture = TouchGesture;
  assert(classify_touch(0, 0) == Gesture::Tap);
  assert(classify_touch(18, 0) == Gesture::Tap);
  assert(classify_touch(29, 0) == Gesture::Ignore);
  assert(classify_touch(0, -30) == Gesture::VerticalSwipe);
  assert(classify_touch(32, 0) == Gesture::HorizontalSwipe);
  assert(classify_touch(48, 0) == Gesture::HorizontalSwipe);
  assert(classify_touch(-80, 10) == Gesture::HorizontalSwipe);
  assert(classify_touch(0, 48) == Gesture::VerticalSwipe);
  assert(classify_touch(40, 40) == Gesture::Ignore);

  assert(app_menu_hit(-78, -78) == 0);
  assert(app_menu_hit(78, -78) == 1);
  assert(app_menu_hit(-78, 74) == 2);
  assert(app_menu_hit(78, 74) == 3);
  assert(app_menu_hit(-78, -18) == 0);  // icon label area
  assert(app_menu_hit(0, 0) == -1);

  assert(!voice_is_speaking(false, false));
  assert(voice_is_speaking(true, false));  // provider TTS remains active between 40 ms blocks
  assert(voice_is_speaking(false, true));  // queued audio remains after tts.end
  assert(animation_frame_at(10000, 10000, 24, 101) == 0);
  assert(animation_frame_at(10042, 10000, 24, 101) == 1);
  assert(animation_frame_at(14209, 10000, 24, 101) == 0);  // seamless sequence wrap
  assert(animation_frame_at(20000, 20000, 0, 101) == 0);
}
