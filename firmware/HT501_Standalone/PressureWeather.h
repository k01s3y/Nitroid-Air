#pragma once

#include <math.h>
#include <stdint.h>

// Approximate barometer hint from the three-hour change, in hPa.
// These are display thresholds, not a meteorological forecast standard.
namespace pressure_weather {
enum class Kind : uint8_t { Unknown, Steady, Rising, Falling };

inline Kind classify(float deltaHpa) {
  if (!isfinite(deltaHpa)) return Kind::Unknown;
  if (deltaHpa > 1.5f) return Kind::Rising;
  if (deltaHpa < -1.5f) return Kind::Falling;
  return Kind::Steady;
}

inline const char *label(Kind kind, bool english = false) {
  if (english) {
    switch (kind) {
      case Kind::Rising: return "Clearing possible";
      case Kind::Falling: return "Rain possible";
      case Kind::Steady: return "No clear trend";
      default: return "Need 3 hours of data";
    }
  }
  switch (kind) {
    case Kind::Rising: return "Возможно прояснение";
    case Kind::Falling: return "Возможны осадки";
    case Kind::Steady: return "Без явной тенденции";
    default: return "Нужно 3 ч истории";
  }
}

inline const char *code(Kind kind) {
  switch (kind) {
    case Kind::Rising: return "clearing";
    case Kind::Falling: return "rain_possible";
    case Kind::Steady: return "stable";
    default: return "unknown";
  }
}

inline const char *direction(float deltaHpa) {
  if (!isfinite(deltaHpa)) return "unknown";
  return deltaHpa > 0.5f ? "rising" : deltaHpa < -0.5f ? "falling" : "steady";
}

inline const char *description(Kind kind) {
  switch (kind) {
    case Kind::Rising: return "Давление растёт; возможно прояснение";
    case Kind::Falling: return "Давление падает; возможны осадки";
    case Kind::Steady: return "Изменение давления пока не даёт выраженной тенденции";
    default: return "Нужны свежие данные и не менее трёх часов наблюдений";
  }
}

// Shared by the TFT accessor and the HTTP snapshot. Do not expose a cached
// hint after sensor/storage failure, a clock jump, or a stalled history worker.
inline bool cacheUsable(bool historyReady, bool historyReadOk,
                        uint32_t now, uint32_t utc,
                        uint32_t computedUptime, uint32_t computedEpoch,
                        bool pressureValid, uint32_t published,
                        uint32_t pressureAge) {
  const uint32_t sampleAge = now - published;
  const uint32_t trendAge = now - computedUptime;
  if (!historyReady || !historyReadOk || !utc || !computedEpoch ||
      trendAge > 90 || !pressureValid || sampleAge > 5 ||
      pressureAge == UINT32_MAX || pressureAge >= 5 - sampleAge) return false;
  const int64_t drift = int64_t(utc) - computedEpoch - int64_t(trendAge);
  return drift >= -3 && drift <= 3;
}
}  // namespace pressure_weather
