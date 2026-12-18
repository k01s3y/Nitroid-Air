#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

// User-defined local hints, not a judgement of lighting compliance. No storage,
// I/O, allocation or clock access; the caller supplies fresh lux and millis().
namespace light_rules {
constexpr uint8_t MaxRules = 6;
constexpr size_t MaxTextBytes = 128, MaxTextCharacters = 64;
constexpr uint32_t MaxThresholdLux = 120000, HoldMs = 5000;
enum class Comparison : uint8_t { Lt = 0, Gt = 1 };
struct Rule {
  uint32_t thresholdLux = 300;
  uint8_t enabled = 1;
  Comparison op = Comparison::Lt;
  char text[MaxTextBytes + 1]{};
  uint8_t reserved = 0;
};
struct Config {
  uint16_t version = 1;
  uint8_t enabled = 0, count = 0;
  Rule rules[MaxRules];
};
static_assert(sizeof(Rule) == 136 && sizeof(Config) == 820, "Stable light-rules NVS layout");

inline bool validText(const char* text) {
  size_t bytes = 0, characters = 0;
  while (bytes <= MaxTextBytes && text[bytes]) {
    const uint8_t first = uint8_t(text[bytes]);
    unsigned length; uint32_t cp;
    if (first < 0x80) { length = 1; cp = first; }
    else if (first >= 0xc2 && first <= 0xdf) { length = 2; cp = first & 0x1f; }
    else if (first >= 0xe0 && first <= 0xef) { length = 3; cp = first & 0x0f; }
    else if (first >= 0xf0 && first <= 0xf4) { length = 4; cp = first & 7; }
    else return false;
    if (bytes + length > MaxTextBytes) return false;
    for (unsigned j = 1; j < length; ++j) {
      const uint8_t next = uint8_t(text[bytes + j]);
      if ((next & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (next & 0x3f);
    }
    if ((length == 2 && cp < 0x80) || (length == 3 && cp < 0x800) ||
        (length == 4 && cp < 0x10000) || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp < 0x20 || cp == 0x7f) return false;
    if (++characters > MaxTextCharacters) return false;
    bytes += length;
  }
  return bytes <= MaxTextBytes && characters > 0;
}
inline bool validConfig(const Config& config) {
  if (config.version != 1 || config.enabled > 1 || config.count > MaxRules) return false;
  for (uint8_t i = 0; i < config.count; ++i) {
    const auto& rule = config.rules[i];
    if (rule.enabled > 1 || rule.reserved || rule.thresholdLux > MaxThresholdLux ||
        (rule.op != Comparison::Lt && rule.op != Comparison::Gt) || !validText(rule.text)) return false;
  }
  return true;
}
struct Snapshot {
  bool enabled = false, lightValid = false;
  uint8_t activeMask = 0, activeCount = 0, firstRule = 255;
  char firstText[MaxTextBytes + 1]{};
  float lux = 0;
  uint32_t updatedMs = 0;
};
class Evaluator {
 public:
  void reset() { for (auto& state : states_) state = State{}; }
  Snapshot evaluate(const Config& config, uint32_t now, bool valid, float lux) {
    Snapshot result;
    result.updatedMs = now;
    result.enabled = config.enabled != 0;
    result.lightValid = valid && isfinite(lux) && lux >= 0;
    result.lux = result.lightValid ? lux : 0;
    if (!result.enabled || !result.lightValid) { reset(); return result; }
    for (uint8_t i = 0; i < MaxRules; ++i) {
      auto& state = states_[i];
      if (i >= config.count || !config.rules[i].enabled) { state = State{}; continue; }
      const auto& rule = config.rules[i];
      const float threshold = float(rule.thresholdLux);
      const float hysteresis = fmaxf(5.0f, threshold * 0.1f);
      const bool change = state.active
        ? (rule.op == Comparison::Lt ? lux >= threshold + hysteresis : lux <= fmaxf(0, threshold - hysteresis))
        : (rule.op == Comparison::Lt ? lux < threshold : lux > threshold);
      if (!change) state.pending = false;
      else if (!state.pending) { state.pending = true; state.since = now; }
      else if (uint32_t(now - state.since) >= HoldMs) { state.active = !state.active; state.pending = false; }
      if (!state.active) continue;
      result.activeMask |= uint8_t(1u << i);
      ++result.activeCount;
      if (result.firstRule == 255) {
        result.firstRule = i;
        memcpy(result.firstText, rule.text, sizeof(result.firstText));
        result.firstText[MaxTextBytes] = 0;
      }
    }
    return result;
  }
 private:
  struct State { bool active = false, pending = false; uint32_t since = 0; };
  State states_[MaxRules];
};
}  // namespace light_rules
