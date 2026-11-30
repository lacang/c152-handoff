#include <M5Unified.h>
#include <cstdlib>

#include "fish_animation.h"

namespace {
constexpr int kTouchThreshold = 35;
constexpr uint32_t kFrameIntervalMs = 50;

bool touch_active = false;
int touch_start_x = 0;
int touch_start_y = 0;
int touch_x = 0;
int touch_y = 0;
char last_gesture[24] = "NONE";
char last_button[16] = "NONE";
uint32_t last_frame_ms = 0;

void draw_ui(uint32_t now_ms) {
  const int width = M5.Display.width();
  const int height = M5.Display.height();

  M5.Display.startWrite();
  M5.Display.fillScreen(TFT_BLACK);
  c152::draw_fish(M5.Display, width / 2, 329, now_ms);

  M5.Display.setTextSize(2);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.drawCenterString("C152 GREENFIELD", width / 2, 42);
  M5.Display.drawCenterString("TOUCH / BUTTON CHECK", width / 2, 78);
  M5.Display.drawFastHLine(36, 112, width - 72, TFT_DARKGREY);

  char line[48];
  snprintf(line, sizeof(line), "BUTTON: %s", last_button);
  M5.Display.drawString(line, 38, 132);
  snprintf(line, sizeof(line), "GESTURE: %s", last_gesture);
  M5.Display.drawString(line, 38, 176);

  if (touch_active) {
    snprintf(line, sizeof(line), "X:%03d Y:%03d", touch_x, touch_y);
    M5.Display.drawString(line, 38, 220);
    M5.Display.drawCircle(touch_x, touch_y, 18, TFT_CYAN);
    M5.Display.fillCircle(touch_x, touch_y, 4, TFT_CYAN);
  } else {
    M5.Display.drawCenterString("TOUCH THE SCREEN", width / 2, 220);
  }

  M5.Display.drawCenterString("A / B BUTTONS ARE ALSO ACTIVE", width / 2, height - 64);
  M5.Display.drawCenterString("USB SERIAL: 115200", width / 2, height - 32);
  M5.Display.endWrite();
}

void finish_gesture() {
  const int dx = touch_x - touch_start_x;
  const int dy = touch_y - touch_start_y;
  const int abs_dx = std::abs(dx);
  const int abs_dy = std::abs(dy);

  if (abs_dx < kTouchThreshold && abs_dy < kTouchThreshold) {
    snprintf(last_gesture, sizeof(last_gesture), "TAP");
  } else if (abs_dx >= abs_dy) {
    snprintf(last_gesture, sizeof(last_gesture), "%s",
             dx < 0 ? "SWIPE LEFT" : "SWIPE RIGHT");
  } else {
    snprintf(last_gesture, sizeof(last_gesture), "%s",
             dy < 0 ? "SWIPE UP" : "SWIPE DOWN");
  }
}
}  // namespace

void setup() {
  auto config = M5.config();
  M5.begin(config);
  Serial.begin(115200);
  M5.Display.setRotation(0);
  draw_ui(millis());
  Serial.println("C152 greenfield touch probe with local fish ready");
}

void loop() {
  M5.update();
  bool redraw = false;

  if (M5.BtnA.wasPressed()) {
    snprintf(last_button, sizeof(last_button), "A");
    Serial.println("BUTTON A");
    redraw = true;
  }
  if (M5.BtnB.wasPressed()) {
    snprintf(last_button, sizeof(last_button), "B");
    Serial.println("BUTTON B");
    redraw = true;
  }

  const auto touch_count = M5.Touch.getCount();
  if (touch_count > 0) {
    const auto point = M5.Touch.getDetail(0);
    if (!touch_active) {
      touch_active = true;
      touch_start_x = point.x;
      touch_start_y = point.y;
      snprintf(last_gesture, sizeof(last_gesture), "TRACKING");
    }
    touch_x = point.x;
    touch_y = point.y;
  } else if (touch_active) {
    finish_gesture();
    touch_active = false;
    Serial.printf("%s: (%d,%d) -> (%d,%d)\n",
                  last_gesture, touch_start_x, touch_start_y, touch_x, touch_y);
    redraw = true;
  }

  const uint32_t now_ms = millis();
  if (redraw || now_ms - last_frame_ms >= kFrameIntervalMs) {
    draw_ui(now_ms);
    last_frame_ms = now_ms;
  }

  M5.delay(12);
}
