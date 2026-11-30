#pragma once

#include <M5Unified.h>

namespace c152 {

// Draw one frame of the local idle mascot. No network or model calls are used.
void draw_fish(lgfx::LGFX_Device& display, int center_x, int center_y,
               uint32_t now_ms);

}  // namespace c152
