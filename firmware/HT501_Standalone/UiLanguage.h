#pragma once

#include <stdint.h>
#include <string.h>

namespace ui_language {
// Unset is reserved for onboarding. Older configured devices keep Russian.
enum class Choice : uint8_t { Unset = 0, Russian = 1, English = 2 };

inline Choice initial(uint8_t stored, bool configured) {
  if (stored == uint8_t(Choice::English)) return Choice::English;
  if (stored == uint8_t(Choice::Russian) || configured) return Choice::Russian;
  return Choice::Unset;
}

inline Choice parse(const char *code) {
  if (code && !strcmp(code, "ru")) return Choice::Russian;
  if (code && !strcmp(code, "en")) return Choice::English;
  return Choice::Unset;
}

inline const char *code(Choice language) {
  return language == Choice::English ? "en" : "ru";
}

template<typename Store>
inline bool persist(Store &store, Choice language) {
  if (language != Choice::English && language != Choice::Russian) return false;
  const uint8_t value = uint8_t(language);
  if (store.getUChar("language", 0) == value) return true;
  return store.putUChar("language", value) == sizeof(value) &&
         store.getUChar("language", 0) == value;
}
}  // namespace ui_language
