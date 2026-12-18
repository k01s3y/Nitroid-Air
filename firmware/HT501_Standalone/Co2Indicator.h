#pragma once

#include <stdint.h>

namespace co2_indicator {
constexpr uint16_t RedThresholdPpm = 800;
constexpr uint16_t MaximumValidPpm = 10000;

inline bool isHigh(uint16_t ppm) { return ppm >= RedThresholdPpm; }
inline uint32_t color(bool usable, uint16_t ppm) {
  if (!usable || ppm > MaximumValidPpm) return 0;
  return isHigh(ppm) ? 0xFF0000u : 0x00FF00u;
}
}  // namespace co2_indicator
