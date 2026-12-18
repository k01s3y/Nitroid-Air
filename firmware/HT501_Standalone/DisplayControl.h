#pragma once

#include <stdint.h>
#include <math.h>

// Pure display policy. The caller owns sensor freshness, GPIO/PWM and settings.
// No bus, filesystem, network or flash operations belong in this class.
class DisplayControl {
 public:
  struct Brightness {
    uint8_t percent;
    bool automatic;
  };

  static uint8_t brightnessForLux(float lux, uint8_t autoMin = 1) {
    autoMin = autoMin < 1 ? 1 : (autoMin > 100 ? 100 : autoMin);
    static const float levels[] = {1, 5, 20, 100, 300, 1000, 3000};
    static const uint8_t percent[] = {1, 10, 20, 40, 60, 85, 100};
    if (!isfinite(lux) || lux <= 1) return autoMin;
    for (unsigned i = 1; i < sizeof(levels) / sizeof(levels[0]); ++i) {
      if (lux <= levels[i]) {
        const float fraction = (lux - levels[i-1]) / (levels[i] - levels[i-1]);
        const uint8_t value = uint8_t(percent[i-1] + fraction * (percent[i] - percent[i-1]) + 0.5f);
        return value < autoMin ? autoMin : value;
      }
    }
    return 100;
  }

  Brightness update(uint32_t now, uint8_t manual, bool autoRequested,
                    bool pwmAvailable, bool lightFresh, float lux, uint8_t autoMin = 1) {
    manual = manual < 1 ? 1 : (manual > 100 ? 100 : manual);
    autoMin = autoMin < 1 ? 1 : (autoMin > 100 ? 100 : autoMin);
    const bool useAuto = autoRequested && pwmAvailable && lightFresh &&
                         isfinite(lux) && lux >= 0;
    if (!initialized_) {
      initialized_ = true;
      brightness_ = manual;
      lastStepMs_ = now;
    }
    if (!useAuto) {
      // Sensor failure or explicit manual mode uses the saved manual level.
      // An absent sensor is never interpreted as a dark room.
      autoWasActive_ = false;
      brightness_ = target_ = manual;
      lastStepMs_ = now;
      return {brightness_, false};
    }
    if (!autoWasActive_) {
      filteredLux_ = lux;
      target_ = brightnessForLux(filteredLux_, autoMin);
      autoMin_ = autoMin;
      lastFilterMs_ = lastStepMs_ = now;
      autoWasActive_ = true;
    } else if (autoMin != autoMin_ || uint32_t(now - lastFilterMs_) >= 250) {
      // A changed floor updates the target immediately, but does not accelerate
      // the lux filter or bypass the bounded brightness steps below.
      if (uint32_t(now - lastFilterMs_) >= 250) {
        lastFilterMs_ = now;
        filteredLux_ += (lux - filteredLux_) * 0.125f;
      }
      const uint8_t proposed = brightnessForLux(filteredLux_, autoMin);
      const int delta = int(proposed) - int(target_);
      if (autoMin != autoMin_ || delta >= 2 || delta <= -2 || proposed == autoMin || proposed == 100)
        target_ = proposed;
      autoMin_ = autoMin;
    }
    if (uint32_t(now - lastStepMs_) >= 100) {
      // Do not catch up after a blocked loop: one bounded step prevents flashes.
      lastStepMs_ = now;
      if (brightness_ < target_)
        brightness_ = uint8_t(target_ - brightness_ > 2 ? brightness_ + 2 : target_);
      else if (brightness_ > target_)
        --brightness_;
    }
    return {brightness_, true};
  }

  bool consumeGesture(uint32_t now, uint32_t count, uint32_t eventMs,
                      bool sensorFresh, bool enabled) {
    if (count == seenGestures_) return false;
    // Consume also while disabled/unhealthy: enabling cannot replay an old wave.
    seenGestures_ = count;
    if (!enabled || !sensorFresh || uint32_t(now - eventMs) > 800) return false;
    if (haveToggle_ && uint32_t(now - lastToggleMs_) < 2000) return false;
    haveToggle_ = true;
    lastToggleMs_ = now;
    return true;
  }

  bool consumeBrightnessGesture(uint32_t now, uint32_t count, uint32_t eventMs,
                                bool sensorFresh, bool enabled) {
    if (count == seenBrightnessGestures_) return false;
    seenBrightnessGestures_ = count;
    if (!enabled || !sensorFresh || uint32_t(now - eventMs) > 800) return false;
    if (haveBrightnessGesture_ && uint32_t(now - lastBrightnessGestureMs_) < 400)
      return false;
    haveBrightnessGesture_ = true;
    lastBrightnessGestureMs_ = now;
    return true;
  }

 private:
  bool initialized_ = false, autoWasActive_ = false, haveToggle_ = false;
  uint8_t brightness_ = 38, target_ = 38, autoMin_ = 1;
  float filteredLux_ = 0;
  uint32_t lastFilterMs_ = 0, lastStepMs_ = 0;
  uint32_t seenGestures_ = 0, lastToggleMs_ = 0;
  uint32_t seenBrightnessGestures_ = 0, lastBrightnessGestureMs_ = 0;
  bool haveBrightnessGesture_ = false;
};
