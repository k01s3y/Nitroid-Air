#pragma once
#include <stdint.h>
#include <stddef.h>

namespace monitor {
constexpr uint16_t HISTORY_MAGIC = 0x484D;
constexpr uint8_t HISTORY_LEGACY_VERSION = 1;
constexpr uint8_t HISTORY_VERSION = 2;
constexpr size_t HISTORY_LEGACY_RECORD_BYTES = 32;
constexpr size_t HISTORY_RECORD_BYTES = 40;
constexpr size_t HISTORY_CAPACITY = 10080;
constexpr uint8_t FLAG_CO2 = 1u << 0;
constexpr uint8_t FLAG_TEMP = 1u << 1;
constexpr uint8_t FLAG_RH = 1u << 2;
constexpr uint8_t FLAG_PRESSURE = 1u << 3;
constexpr uint8_t FLAG_TIME = 1u << 4;
constexpr uint8_t FLAG_VOC = 1u << 5;
constexpr uint8_t FLAG_NOX = 1u << 6;
constexpr uint8_t FLAG_LIGHT = 1u << 7;
constexpr uint8_t FLAG_TEMPERATURE = FLAG_TEMP;
constexpr uint8_t FLAG_HUMIDITY = FLAG_RH;
constexpr uint8_t FLAG_TIME_KNOWN = FLAG_TIME;

// The in-memory structure is deliberately naturally aligned. Only the explicit
// codec below defines the portable representation: v1=32 bytes, v2=40 bytes.
struct HistoryRecord {
  uint16_t magic = HISTORY_MAGIC;
  uint8_t version = HISTORY_VERSION;
  uint8_t flags = 0;
  uint32_t sequence = 0;
  uint32_t session = 0;
  uint32_t epoch = 0;
  uint32_t uptimeSec = 0;
  uint16_t co2 = 0;
  int16_t tempCenti = 0;
  uint16_t rhCenti = 0;
  uint32_t pressurePa = 0;
  uint16_t vocIndex = 0;
  uint16_t noxIndex = 0;
  uint32_t illuminanceDeciLux = 0;
  uint16_t crc16 = 0;
};

inline uint16_t historyCrc16(const uint8_t *data, size_t n) {
  uint16_t crc = 0xFFFF;
  while (n--) {
    crc ^= static_cast<uint16_t>(*data++) << 8;
    for (uint8_t b = 0; b < 8; ++b)
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                           : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}
inline void historyPut16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8);
}
inline void historyPut32(uint8_t *p, uint32_t v) {
  for (uint8_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
inline uint16_t historyGet16(const uint8_t *p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
inline uint32_t historyGet32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline size_t historyRecordBytes(uint8_t version) {
  return version == HISTORY_LEGACY_VERSION ? HISTORY_LEGACY_RECORD_BYTES :
         version == HISTORY_VERSION ? HISTORY_RECORD_BYTES : 0;
}
inline void encodeHistoryRecord(const HistoryRecord &r, uint8_t *out) {
  historyPut16(out, HISTORY_MAGIC); out[2] = HISTORY_VERSION; out[3] = r.flags;
  historyPut32(out + 4, r.sequence); historyPut32(out + 8, r.session);
  historyPut32(out + 12, r.epoch); historyPut32(out + 16, r.uptimeSec);
  historyPut16(out + 20, r.co2); historyPut16(out + 22, static_cast<uint16_t>(r.tempCenti));
  historyPut16(out + 24, r.rhCenti); historyPut32(out + 26, r.pressurePa);
  historyPut16(out + 30, r.vocIndex); historyPut16(out + 32, r.noxIndex);
  historyPut32(out + 34, r.illuminanceDeciLux);
  historyPut16(out + 38, historyCrc16(out, 38));
}
inline bool decodeHistoryRecord(const uint8_t *in, HistoryRecord &r,
                                size_t bytes = HISTORY_RECORD_BYTES) {
  if (!in || bytes < 4 || historyGet16(in) != HISTORY_MAGIC ||
      !historyRecordBytes(in[2]) || bytes != historyRecordBytes(in[2]) ||
      (in[2] == HISTORY_LEGACY_VERSION && (in[3] & 0xE0)) ||
      historyGet16(in + bytes - 2) != historyCrc16(in, bytes - 2)) return false;
  const uint32_t epoch = historyGet32(in + 12);
  if (((in[3] & FLAG_TIME) != 0) != (epoch != 0)) return false;
  if (in[2] == HISTORY_VERSION &&
      (((in[3] & FLAG_VOC) && (historyGet16(in + 30) < 1 || historyGet16(in + 30) > 500)) ||
       ((in[3] & FLAG_NOX) && (historyGet16(in + 32) < 1 || historyGet16(in + 32) > 500)) ||
       ((in[3] & FLAG_LIGHT) && historyGet32(in + 34) > 1200000))) return false;
  r.magic = HISTORY_MAGIC; r.version = in[2]; r.flags = in[3];
  r.sequence = historyGet32(in + 4); r.session = historyGet32(in + 8);
  r.epoch = epoch; r.uptimeSec = historyGet32(in + 16);
  r.co2 = historyGet16(in + 20);
  const uint16_t t = historyGet16(in + 22);
  r.tempCenti = static_cast<int16_t>(t < 0x8000 ? static_cast<int32_t>(t) : static_cast<int32_t>(t) - 65536);
  r.rhCenti = historyGet16(in + 24); r.pressurePa = historyGet32(in + 26);
  r.vocIndex = in[2] == HISTORY_VERSION ? historyGet16(in + 30) : 0;
  r.noxIndex = in[2] == HISTORY_VERSION ? historyGet16(in + 32) : 0;
  r.illuminanceDeciLux = in[2] == HISTORY_VERSION ? historyGet32(in + 34) : 0;
  r.crc16 = historyGet16(in + bytes - 2);
  return true;
}
}  // namespace monitor
