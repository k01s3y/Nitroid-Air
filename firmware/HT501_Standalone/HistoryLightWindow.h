#pragma once

#include <stdint.h>

namespace monitor {

// One equally weighted mean per completed minute, never a held sensor value.
// The caller marks a minute valid only after its fresh-sample coverage check.
// A 30-minute point is usable only when every minute was observed in order
// in this session/window and at least 23 (ceil(30 * 0.75)) means are valid.
class HistoryLightWindow {
 public:
  struct Result {
    bool due = false;
    bool valid = false;
    float lux = 0;
  };

  static constexpr uint32_t kMinutesPerWindow = 30;
  static constexpr uint8_t kMinValidMinutes = 23;
  static constexpr float kMaxLux = 120000.0f;

  // minute is the zero-based, finalized uptime minute. Boundaries 29, 59, ...
  // correspond to record uptime (minute + 1) * 60, not an instant sample.
  // Feed chronological minutes, including minutes with no usable light data.
  // Repeated/late inputs cannot change a completed result or count twice.
  // A new session resets state even when its minute numbering is unchanged.
  Result add(uint32_t session, uint32_t minute,
             bool minuteValid, float minuteLux) {
    Result result;
    if (!started_ || session != session_) {
      clearWindow();
      session_ = session;
      started_ = true;
    } else {
      // Unsigned distance accepts forward uint32 wrap and rejects stale
      // minutes. A jump of half the counter range is deliberately ambiguous.
      const uint32_t advance = minute - lastMinute_;
      if (advance == 0 || advance >= 0x80000000u) return result;
      if (minute / kMinutesPerWindow != lastMinute_ / kMinutesPerWindow)
        clearWindow();
    }
    lastMinute_ = minute;
    ++observedMinutes_;
    // Both comparisons reject NaN; the upper bound also rejects infinity.
    // Invalid/stale minutes still count as observed, but never enter the sum.
    if (minuteValid && minuteLux >= 0.0f && minuteLux <= kMaxLux) {
      sum_ += minuteLux;
      ++validMinutes_;
    }
    if (minute % kMinutesPerWindow != kMinutesPerWindow - 1) return result;

    result.due = true;
    result.valid = observedMinutes_ == kMinutesPerWindow &&
                   validMinutes_ >= kMinValidMinutes;
    if (result.valid) result.lux = static_cast<float>(sum_ / validMinutes_);
    // An invalid due result is a gap, not zero lux. The caller must persist
    // its invalid flag and must not interpolate across missing windows.
    // If the boundary minute itself is missing, there is no synthesized point.
    return result;
  }

  void reset() { *this = HistoryLightWindow{}; }

 private:
  void clearWindow() {
    sum_ = 0;
    observedMinutes_ = 0;
    validMinutes_ = 0;
  }

  double sum_ = 0;
  uint32_t session_ = 0;
  uint32_t lastMinute_ = 0;
  uint8_t observedMinutes_ = 0;
  uint8_t validMinutes_ = 0;
  bool started_ = false;
};

}  // namespace monitor
