#pragma once

#include <cstddef>
#include <cstdint>

inline bool voice_is_speaking(bool tts_active, bool speaker_busy) {
  return tts_active || speaker_busy;
}

inline size_t animation_frame_at(uint32_t now_ms, uint32_t started_ms,
                                 uint32_t frames_per_second, size_t frame_count) {
  if (frames_per_second == 0 || frame_count == 0) return 0;
  const uint64_t elapsed_frames =
      static_cast<uint64_t>(static_cast<uint32_t>(now_ms - started_ms)) * frames_per_second / 1000;
  return static_cast<size_t>(elapsed_frames % frame_count);
}
