#pragma once

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

// Approximate reduction using the ICAO standard atmosphere, not measured
// outdoor temperature. The indoor sensor must not introduce weather changes.
namespace pressure_reference {
struct Config {
  uint32_t version = 1;
  float altitudeM = 0;
  uint8_t seaLevel = 0;
  uint8_t reserved[3]{};
};
static_assert(sizeof(Config) == 12, "Stable NVS pressure configuration");

inline bool valid(const Config &c) {
  return c.version == 1 && c.seaLevel <= 1 && isfinite(c.altitudeM) &&
      c.altitudeM >= -500 && c.altitudeM <= 5000 &&
      !c.reserved[0] && !c.reserved[1] && !c.reserved[2];
}

// Strict decimal input, at most one fractional digit, including zero and
// negative elevations. Reject exponent notation, NaN and trailing garbage.
inline bool parseAltitude(const char *text, float &altitudeM) {
  if (!text || !*text) return false;
  const char *p = text;
  if (*p == '-') ++p;
  unsigned digits = 0;
  while (*p >= '0' && *p <= '9') { ++p; if (++digits > 5) return false; }
  if (!digits) return false;
  if (*p == '.') {
    ++p;
    if (*p < '0' || *p > '9') return false;
    ++p;
  }
  if (*p) return false;
  const float value = strtof(text, nullptr);
  if (!isfinite(value) || value < -500 || value > 5000) return false;
  altitudeM = value;
  return true;
}

inline float seaLevelPa(float stationPa, float altitudeM) {
  if (!isfinite(stationPa) || stationPa < 30000 || stationPa > 110000 ||
      !isfinite(altitudeM) || altitudeM < -500 || altitudeM > 5000) return NAN;
  return stationPa / powf(1.0f - altitudeM / 44330.0f, 5.255f);
}

inline float displayedPa(float stationPa, const Config &c) {
  if (!valid(c)) return NAN;
  return c.seaLevel ? seaLevelPa(stationPa, c.altitudeM) : stationPa;
}
inline const char *name(const Config &c) { return c.seaLevel ? "sea_level" : "station"; }
}  // namespace pressure_reference
