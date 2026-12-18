#pragma once

#include <Arduino.h>
#include "Co2Indicator.h"

namespace board_light {
constexpr uint8_t Pin = 8;  // This YD-C3 board: physically verified RGB, GRB order.
constexpr uint8_t Manual = 0, Co2 = 1;

inline uint32_t selectedColor(uint8_t mode, uint32_t manualColor,
                              bool co2Usable, uint16_t co2Ppm) {
  if (mode == Manual) return manualColor;
  return mode == Co2 ? co2_indicator::color(co2Usable, co2Ppm) : 0;
}

// Pure calculation: the web-controlled nightlight has no screen-state input.
inline uint32_t scaledColor(bool on, uint8_t brightness, uint32_t color) {
  if (!on) return 0;
  const uint8_t level = brightness < 1 ? 1 : (brightness > 100 ? 100 : brightness);
  const uint32_t red = (((color >> 16) & 255u) * level + 50u) / 100u;
  const uint32_t green = (((color >> 8) & 255u) * level + 50u) / 100u;
  const uint32_t blue = ((color & 255u) * level + 50u) / 100u;
  return (red << 16) | (green << 8) | blue;
}
}  // namespace board_light

class BoardLight {
 public:
  void begin() { lastColor_ = UINT32_MAX; write(0); }

  void apply(bool on, uint8_t brightness, uint32_t color,
             uint8_t mode = board_light::Manual, bool co2Usable = false,
             uint16_t co2Ppm = 0) {
    write(board_light::scaledColor(on, brightness,
      board_light::selectedColor(mode, color, co2Usable, co2Ppm)));
  }

 private:
  uint32_t lastColor_ = UINT32_MAX;
  void write(uint32_t color) {
    if (color == lastColor_) return;
    // Arduino's void API has no acknowledgement; this caches the last command.
    rgbLedWriteOrdered(board_light::Pin, LED_COLOR_ORDER_GRB,
                       uint8_t(color >> 16), uint8_t(color >> 8), uint8_t(color));
    lastColor_ = color;
  }
};
