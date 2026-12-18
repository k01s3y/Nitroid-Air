#pragma once
#ifdef MONITOR_HISTORY_TEST
#include "tests/history_mock_fs.h"
#else
#include <FS.h>
#endif
#include "HistoryRecord.h"
#include <stdio.h>
#include <string.h>

namespace monitor {
class HistoryStore {
 public:
  static constexpr size_t SEGMENT_RECORDS = 128;
  static constexpr size_t SEGMENT_COUNT = 80;
  static constexpr size_t BUFFER_RECORDS = 5;

  // Keep the existing on-disk filenames and sequence arithmetic during the
  // USB migration. The 768 KiB OTA data partition has 192 4 KiB blocks.
  // A full v2 segment (5,120 B) needs two blocks, including the CTZ link.
  // Budget the same for repair.tmp and leave room for metadata and COW.
  static_assert((SEGMENT_COUNT - 1) * SEGMENT_RECORDS >= HISTORY_CAPACITY,
                "recycling a segment would remove a retained minute");
  static_assert(SEGMENT_RECORDS * HISTORY_RECORD_BYTES + sizeof(uint32_t) <= 8192 &&
                (SEGMENT_COUNT + 1) * 2 + 24 <= 0xc0000 / 4096,
                "review LittleFS capacity before increasing history storage");

  // FS must already be mounted. Never calls format(), begin(), or deletes the
  // history directory. The caller serializes all access, including visit().
  bool begin(fs::FS &storage) {
    _fs = &storage; _ready = false; _pending = 0; _next = 0; _used = 0;
    memset(_segments, 0, sizeof(_segments)); _error[0] = 0;
    auto root = _fs->open("/", "r");
    if (!root || !root.isDirectory()) return fail("history filesystem is not mounted");
    root.close();
    if (!_fs->exists("/history") && !_fs->mkdir("/history")) return fail("cannot create history directory");
    auto dir = _fs->open("/history", "r");
    if (!dir || !dir.isDirectory()) return fail("history path is not a directory");
    dir.close();
    for (size_t slot = 0; slot < SEGMENT_COUNT; ++slot) if (!scan(slot)) return false;
    // This file is only a copy of an existing canonical segment. A power cut
    // before atomic rename leaves the original intact; it is never new data.
    if (_fs->exists(TEMP) && !_fs->remove(TEMP)) return fail("cannot remove incomplete history repair");
    _ready = true;
    return true;
  }

  bool append(HistoryRecord r) {
    if (!_ready) return fail("history is unavailable");
    if (_pending == BUFFER_RECORDS && !flush()) return false;
    if (_next == UINT32_MAX) return fail("history sequence exhausted");
    r.magic = HISTORY_MAGIC; r.version = HISTORY_VERSION;
    if (!(r.flags & FLAG_TIME) || r.epoch == 0) { r.flags &= ~FLAG_TIME; r.epoch = 0; }
    r.sequence = _next;
    uint8_t encoded[HISTORY_RECORD_BYTES]; encodeHistoryRecord(r, encoded);
    HistoryRecord verified;
    if (!decodeHistoryRecord(encoded, verified, sizeof(encoded))) return fail("invalid history sample");
    ++_next;
    r.crc16 = verified.crc16;
    _buffer[_pending++] = r;
    return _pending < BUFFER_RECORDS || flush();
  }

  bool flush() {
    if (!_ready) return fail("history is unavailable");
    while (_pending) {
      const uint32_t group = _buffer[0].sequence / SEGMENT_RECORDS;
      const size_t slot = group % SEGMENT_COUNT;
      const size_t first = _buffer[0].sequence % SEGMENT_RECORDS;
      if (!prepare(slot, group, first)) return false;
      char path[24]; filename(slot, path);
      auto file = _fs->open(path, "a");
      if (!file) return fail("cannot append history segment");
      const size_t amount = _pending < SEGMENT_RECORDS - first ? _pending : SEGMENT_RECORDS - first;
      size_t written = 0;
      uint8_t raw[HISTORY_RECORD_BYTES];
      for (; written < amount; ++written) {
        encodeHistoryRecord(_buffer[written], raw);
        if (file.write(raw, sizeof(raw)) != sizeof(raw)) break;
      }
      file.flush(); file.close();
      // Arduino File exposes no fsync/close status. Reopen and verify each
      // complete record before removing it from the pending RAM buffer.
      auto check = _fs->open(path, "r");
      if (!check) return fail("cannot verify history write");
      const size_t newSize = check.size();
      if (newSize > SEGMENT_RECORDS * HISTORY_RECORD_BYTES) { check.close(); return fail("history segment size invalid"); }
      _used -= _segments[slot].bytes; _used += newSize;
      _segments[slot].bytes = static_cast<uint16_t>(newSize);
      if (!check.seek(static_cast<uint32_t>(first * HISTORY_RECORD_BYTES))) { check.close(); return fail("cannot seek history verification"); }
      size_t committed = 0;
      for (; committed < amount; ++committed) {
        uint8_t expected[HISTORY_RECORD_BYTES];
        encodeHistoryRecord(_buffer[committed], expected);
        if (check.read(raw, sizeof(raw)) != sizeof(raw) || memcmp(raw, expected, sizeof(raw))) break;
        Segment &s = _segments[slot]; s.known = true; s.group = group;
        set(s.valid, first + committed);
        if (!(_buffer[committed].flags & FLAG_TIME)) set(s.unsynced, first + committed);
      }
      check.close();
      for (size_t i = committed; i < _pending; ++i) _buffer[i - committed] = _buffer[i];
      _pending -= committed;
      if (committed != amount) return fail("history write incomplete; pending records retained");
    }
    _error[0] = 0;
    return true;
  }

  size_t count() const { return retained(false); }
  size_t unsyncedCount() const { return retained(true); }
  size_t pendingCount() const { return _pending; }
  size_t usedBytes() const { return _used; }
  const char *error() const { return _error; }

  bool visit(bool (*cb)(const HistoryRecord &, void *), void *ctx) const {
    return visitFrom(0, cb, ctx);
  }
  // Resumable acquisition-order scan. Page readers can release their mutex
  // between batches/network writes and continue from the last sequence + 1.
  bool visitFrom(uint32_t minSequence, bool (*cb)(const HistoryRecord &, void *), void *ctx) const {
    if (!_ready) return fail("history is unavailable");
    if (!cb) return fail("history callback missing");
    if (_next == 0 || minSequence >= _next) return true;
    const uint32_t oldest = cutoff();
    const uint32_t lower = minSequence > oldest ? minSequence : oldest;
    const uint32_t firstGroup = lower / SEGMENT_RECORDS;
    const uint32_t lastGroup = (_next - 1) / SEGMENT_RECORDS;
    for (uint32_t group = firstGroup; group <= lastGroup; ++group) {
      const size_t slot = group % SEGMENT_COUNT;
      const Segment &s = _segments[slot];
      if (!s.known || s.group != group) continue;
      char path[24]; filename(slot, path);
      auto f = _fs->open(path, "r");
      if (!f) return fail("cannot read history segment");
      uint8_t raw[HISTORY_RECORD_BYTES];
      for (size_t i = 0; i < s.bytes / s.recordBytes; ++i) {
        if (f.read(raw, s.recordBytes) != s.recordBytes) { f.close(); return fail("short history read"); }
        if (!hasBit(s.valid, i)) continue;
        HistoryRecord r;
        if (!decodeHistoryRecord(raw, r, s.recordBytes) || r.sequence != group * SEGMENT_RECORDS + i)
          continue;  // A corrupt minute is a gap, never an invented measurement.
        if (r.sequence >= lower && r.sequence < _next && !cb(r, ctx)) { f.close(); return true; }
      }
      f.close();
    }
    for (size_t i = 0; i < _pending; ++i)
      if (_buffer[i].sequence >= lower && !cb(_buffer[i], ctx)) return true;
    return true;
  }

 private:
  static constexpr const char *TEMP = "/history/repair.tmp";
  struct Segment {
    uint32_t group;
    uint16_t bytes;
    uint8_t recordBytes;
    bool known;
    uint8_t valid[16];
    uint8_t unsynced[16];
  };
  fs::FS *_fs = nullptr;
  Segment _segments[SEGMENT_COUNT]{};
  HistoryRecord _buffer[BUFFER_RECORDS]{};
  size_t _pending = 0, _used = 0;
  uint32_t _next = 0;
  bool _ready = false;
  mutable char _error[88]{};
  bool fail(const char *message) const { snprintf(_error, sizeof(_error), "%s", message); return false; }
  static bool hasBit(const uint8_t *p, size_t i) { return (p[i / 8] & (1u << (i % 8))) != 0; }
  static void set(uint8_t *p, size_t i) { p[i / 8] |= static_cast<uint8_t>(1u << (i % 8)); }
  static void filename(size_t slot, char *out) { snprintf(out, 24, "/history/h%02u.bin", static_cast<unsigned>(slot)); }
  uint32_t cutoff() const { return _next > HISTORY_CAPACITY ? _next - HISTORY_CAPACITY : 0; }
  size_t retained(bool onlyUnsynced) const {
    const uint32_t lower = cutoff(); size_t n = 0;
    for (const auto &s : _segments) if (s.known) {
      for (size_t i = 0; i < SEGMENT_RECORDS; ++i) {
        const uint32_t seq = s.group * static_cast<uint32_t>(SEGMENT_RECORDS) + static_cast<uint32_t>(i);
        if (seq >= lower && seq < _next && hasBit(s.valid, i) && (!onlyUnsynced || hasBit(s.unsynced, i))) ++n;
      }
    }
    for (size_t i = 0; i < _pending; ++i)
      if (_buffer[i].sequence >= lower && (!onlyUnsynced || !(_buffer[i].flags & FLAG_TIME))) ++n;
    return n;
  }
  bool scan(size_t slot) {
    char path[24]; filename(slot, path);
    if (!_fs->exists(path)) return true;
    auto f = _fs->open(path, "r");
    if (!f) return fail("cannot open history segment");
    const size_t bytes = f.size();
    if (bytes > SEGMENT_RECORDS * HISTORY_RECORD_BYTES) { f.close(); return fail("oversized history segment; kept untouched"); }
    // Existing files have no separate header. Probe both record widths using
    // CRC and sequence positions, so a damaged first record cannot choose the
    // wrong format and cause retained records to be truncated on the next save.
    Segment candidates[2]{};
    bool foreign[2]{};
    const size_t widths[2]={HISTORY_LEGACY_RECORD_BYTES,HISTORY_RECORD_BYTES};
    for (size_t format = 0; format < 2; ++format) {
      Segment &candidate = candidates[format];
      const size_t width = widths[format];
      candidate.bytes = static_cast<uint16_t>(bytes);
      candidate.recordBytes = static_cast<uint8_t>(width);
      for (size_t i = 0; i < bytes / width; ++i) {
        uint8_t raw[HISTORY_RECORD_BYTES];
        const size_t available = bytes - i * width;
        const size_t amount = available < sizeof(raw) ? available : sizeof(raw);
        if (!f.seek(static_cast<uint32_t>(i * width)) || f.read(raw, amount) != amount) {
          f.close(); return fail("cannot scan history segment");
        }
        if (historyGet16(raw) == HISTORY_MAGIC && !historyRecordBytes(raw[2]) &&
            historyGet16(raw + width - 2) == historyCrc16(raw, width - 2)) {
          f.close(); return fail("unsupported history version; kept untouched");
        }
        HistoryRecord r;
        const size_t otherWidth = historyRecordBytes(raw[2]);
        if (otherWidth && otherWidth != width && amount >= otherWidth &&
            decodeHistoryRecord(raw, r, otherWidth)) foreign[format] = true;
        if (!decodeHistoryRecord(raw, r, width)) continue;
        const uint32_t group = r.sequence / SEGMENT_RECORDS;
        if (i >= SEGMENT_RECORDS || r.sequence % SEGMENT_RECORDS != i ||
            group % SEGMENT_COUNT != slot || (candidate.known && candidate.group != group)) {
          f.close(); return fail("history segment order invalid; kept untouched");
        }
        if (r.sequence == UINT32_MAX) { f.close(); return fail("history sequence exhausted"); }
        candidate.known = true; candidate.group = group; set(candidate.valid, i);
        if (!(r.flags & FLAG_TIME)) set(candidate.unsynced, i);
      }
    }
    if (candidates[0].known && candidates[1].known) {
      f.close(); return fail("ambiguous history format; kept untouched");
    }
    Segment &s = _segments[slot];
    if (candidates[0].known || candidates[1].known) {
      const size_t chosen = candidates[0].known ? 0 : 1;
      if (foreign[chosen] || bytes > SEGMENT_RECORDS * widths[chosen]) {
        f.close(); return fail("mixed or oversized history format; kept untouched");
      }
      s = candidates[chosen];
      for (size_t i = 0; i < SEGMENT_RECORDS; ++i) if (hasBit(s.valid, i)) {
        const uint32_t sequence = s.group * static_cast<uint32_t>(SEGMENT_RECORDS) + static_cast<uint32_t>(i);
        if (sequence >= _next) _next = sequence + 1;
      }
    } else {
      // Only a genuinely incomplete first append may be replaced. Complete
      // but unrecognizable files are preserved instead of guessing a width.
      uint8_t head[4]{};
      const size_t amount = bytes < sizeof(head) ? bytes : sizeof(head);
      if (amount && (!f.seek(0) || f.read(head, amount) != amount)) {
        f.close(); return fail("cannot inspect incomplete history");
      }
      const bool partialV2 = bytes < HISTORY_RECORD_BYTES && amount == sizeof(head) &&
          historyGet16(head) == HISTORY_MAGIC && head[2] == HISTORY_VERSION;
      const bool unknownVersion = amount == sizeof(head) && historyGet16(head) == HISTORY_MAGIC &&
          !historyRecordBytes(head[2]);
      if (unknownVersion || (bytes >= HISTORY_LEGACY_RECORD_BYTES && !partialV2)) {
        f.close(); return fail("history format unrecognized; kept untouched");
      }
      s.bytes = static_cast<uint16_t>(bytes); s.recordBytes = HISTORY_RECORD_BYTES;
    }
    _used += bytes;
    f.close(); return true;
  }
  bool prepare(size_t slot, uint32_t group, size_t first) {
    Segment &s = _segments[slot]; char path[24]; filename(slot, path);
    if (!s.known || s.group != group) {
      if (first != 0) return fail("history segment prefix missing");
      // Eighty segments leave >10080 slots: the entire recycled segment is
      // outside retention even before the first replacement record is added.
      if (s.known && static_cast<uint64_t>(s.group) * SEGMENT_RECORDS + SEGMENT_RECORDS >
                         static_cast<uint64_t>(group) * SEGMENT_RECORDS - HISTORY_CAPACITY)
        return fail("refusing to overwrite retained history");
      auto f = _fs->open(path, "w");
      if (!f) return fail("cannot create history segment");
      f.close(); _used -= s.bytes; memset(&s, 0, sizeof(s));
      s.group = group; s.known = true; s.recordBytes = HISTORY_RECORD_BYTES;
      return true;
    }
    // A previous write may have reached storage while readback failed. Refresh
    // actual length before retrying so no duplicate bytes are ever appended.
    auto current = _fs->open(path, "r");
    if (!current) return fail("cannot inspect history tail");
    const size_t actual = current.size(); current.close();
    if (actual > SEGMENT_RECORDS * s.recordBytes) return fail("history segment size invalid");
    _used -= s.bytes; _used += actual; s.bytes = static_cast<uint16_t>(actual);
    if (s.bytes < first * s.recordBytes) return fail("history segment prefix truncated");
    if (s.recordBytes == HISTORY_RECORD_BYTES && s.bytes == first * HISTORY_RECORD_BYTES) return true;
    // A short write or invalid last record is removed by copy-and-rename.
    // An active v1 segment is converted by the same copy-and-rename transaction.
    // Older segments remain byte-for-byte unchanged until normal ring rotation.
    // LittleFS rename is atomic, including replacement of an existing file.
    auto source = _fs->open(path, "r");
    auto temp = _fs->open(TEMP, "w");
    if (!source || !temp) { source.close(); temp.close(); return fail("cannot repair history tail"); }
    Segment converted = s;
    const bool legacy = s.recordBytes == HISTORY_LEGACY_RECORD_BYTES;
    const size_t expectedBytes = first * HISTORY_RECORD_BYTES;
    uint8_t block[HISTORY_RECORD_BYTES];
    for (size_t i = 0; i < first; ++i) {
      if (source.read(block, s.recordBytes) != s.recordBytes ||
          (legacy && !convertLegacy(block, converted, i)) ||
          temp.write(block, sizeof(block)) != sizeof(block)) {
        source.close(); temp.close(); return fail("history tail repair incomplete");
      }
    }
    temp.flush(); temp.close(); source.close();
    source = _fs->open(path, "r"); temp = _fs->open(TEMP, "r");
    if (!source || !temp || temp.size() != expectedBytes) {
      source.close(); temp.close(); return fail("history tail repair verification failed");
    }
    for (size_t i = 0; i < first; ++i) {
      uint8_t other[HISTORY_RECORD_BYTES];
      if (source.read(block, s.recordBytes) != s.recordBytes ||
          (legacy && !convertLegacy(block, converted, i)) ||
          temp.read(other, sizeof(other)) != sizeof(other) || memcmp(block, other, sizeof(block))) {
        source.close(); temp.close(); return fail("history tail repair mismatch");
      }
    }
    source.close(); temp.close();
    if (!_fs->rename(TEMP, path)) return fail("cannot commit history tail repair");
    _used = _used - s.bytes + expectedBytes;
    s = converted; s.bytes = static_cast<uint16_t>(expectedBytes); s.recordBytes = HISTORY_RECORD_BYTES;
    for (size_t i = first; i < SEGMENT_RECORDS; ++i) {
      s.valid[i / 8] &= static_cast<uint8_t>(~(1u << (i % 8)));
      s.unsynced[i / 8] &= static_cast<uint8_t>(~(1u << (i % 8)));
    }
    return true;
  }
  bool convertLegacy(uint8_t *block, Segment &s, size_t i) const {
    HistoryRecord r;
    if (decodeHistoryRecord(block, r, HISTORY_LEGACY_RECORD_BYTES)) {
      if (r.sequence != s.group * SEGMENT_RECORDS + i) return fail("history conversion sequence changed");
      encodeHistoryRecord(r, block); set(s.valid, i);
      if (!(r.flags & FLAG_TIME)) set(s.unsynced, i);
    } else {
      if (hasBit(s.valid, i)) return fail("history conversion source changed");
      // Keep a gap at the original sequence position, never a fabricated sample.
      memset(block, 0, HISTORY_RECORD_BYTES);
    }
    return true;
  }
};
}  // namespace monitor
