#pragma once

#include <Arduino.h>
#include <Wire.h>
#include "ApdsHeightGesture.h"

// Shared I2C bus on GPIO6/7 at 10 kHz.
// No Wire.begin(), clock changes, GPIO writes, delay(), or display actions.
// Call OpticalSensors::tick() only outside an active S8 UART transaction.
// Every tick does at most ONE register write or ONE bounded register read
// (pointer write + requestFrom). Maximum read payload: 16 bytes / 4 FIFO sets.
// Wire itself is synchronous; its configured timeout bounds bus faults.
namespace optical_detail {
inline bool elapsed(uint32_t now, uint32_t since, uint32_t period) {
  return uint32_t(now - since) >= period;
}
inline bool write8(uint8_t address, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(address);
  Wire.write(reg); Wire.write(value);
  return Wire.endTransmission() == 0;
}
inline bool write16(uint8_t address, uint8_t reg, uint16_t value) {
  Wire.beginTransmission(address);
  Wire.write(reg); Wire.write(uint8_t(value)); Wire.write(uint8_t(value >> 8));
  return Wire.endTransmission() == 0;
}
inline bool read(uint8_t address, uint8_t reg, uint8_t* bytes, uint8_t length) {
  if (!length || length > 16) return false;
  Wire.beginTransmission(address);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  const size_t received = Wire.requestFrom(address, size_t(length), true);
  if (received != length) return false;
  for (uint8_t i = 0; i < length; ++i) {
    if (!Wire.available()) return false;
    bytes[i] = uint8_t(Wire.read());
  }
  return true;
}
}  // namespace optical_detail

class Veml7700Sensor {
 public:
  bool present = false, valid = false;
  float lux = 0;
  uint16_t raw = 0;
  uint32_t lastGoodMs = 0, okCount = 0, ioErrors = 0;

  void begin() { *this = Veml7700Sensor(); }
  const char* status() const { return status_; }
  bool fresh(uint32_t now) const {
    return valid && uint32_t(now - lastGoodMs) <= 1500;
  }

  void tick(uint32_t now) {
    using namespace optical_detail;
    switch (state_) {
      case State::Shutdown:
        // ALS gain 1/8, integration 100 ms, IRQ off, shutdown before configure.
        if (!write16(Address, 0x00, 0x1001)) { fail("not found"); return; }
        present = true;
        status_ = "initializing";
        state_ = State::PowerSaveOff;
        return;
      case State::PowerSaveOff:
        if (!write16(Address, 0x03, 0x0000)) { fail("I2C error"); return; }
        state_ = State::Enable;
        return;
      case State::Enable:
        if (!write16(Address, 0x00, 0x1000)) { fail("I2C error"); return; }
        actionMs_ = millis();  // Wait starts AFTER the synchronous write.
        state_ = State::Verify;
        return;
      case State::Verify: {
        uint8_t bytes[2];
        if (!read(Address, 0x00, bytes, 2)) { fail("I2C error"); return; }
        const uint16_t config = uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
        if (config != 0x1000) { fail("config mismatch"); return; }
        state_ = State::Integrate;
        status_ = "integrating";
        return;
      }
      case State::Integrate:
        // Vishay: startup >=2.5 ms + full integration. Two cycles also discard
        // a possible old integration after MCU-only restart (Adafruit practice).
        if (!elapsed(now, actionMs_, 210)) return;
        state_ = State::Measure;
        lastReadMs_ = now - 250;
        return;
      case State::Measure: {
        if (!elapsed(now, lastReadMs_, 250)) return;
        uint8_t bytes[2];
        if (!read(Address, 0x04, bytes, 2)) { fail("I2C error"); return; }
        lastReadMs_ = millis();
        raw = uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
        if (raw == 0xffff) {
          valid = false;
          status_ = "saturated";
          return;
        }
        // Vishay application-note resolution: 0.0576 lx at x1 / 100 ms.
        // x1/8 => 0.4608 lx/count. High-light correction from Vishay/Adafruit.
        float value = float(raw) * 0.4608f;
        if (value > 1000.0f)
          value = (((6.0135e-13f * value - 9.3924e-9f) * value +
                    8.1488e-5f) * value + 1.0023f) * value;
        lux = value;
        valid = present = true;
        lastGoodMs = millis();
        ++okCount;
        status_ = "ready";
        return;
      }
      case State::Backoff:
        if (elapsed(now, actionMs_, 3000)) state_ = State::Shutdown;
        return;
    }
  }

 private:
  static constexpr uint8_t Address = 0x10;
  enum class State : uint8_t { Shutdown, PowerSaveOff, Enable, Verify, Integrate, Measure, Backoff };
  State state_ = State::Shutdown;
  const char* status_ = "probing";
  uint32_t actionMs_ = 0, lastReadMs_ = 0;
  void fail(const char* reason) {
    ++ioErrors;
    present = valid = false;
    status_ = reason;
    actionMs_ = millis();
    state_ = State::Backoff;
  }
};

class Apds9960Sensor {
 public:
  struct SessionDiagnostic {
    uint32_t sequence = 0, ageMs = 0;
    uint32_t raw = 0, accepted = 0, weak = 0, saturated = 0;
    int16_t deltaUd = 0, deltaLr = 0;
    const char* reason = "none";
  };
  bool present = false, ready = false;
  uint8_t chipId = 0;
  const char* lastGesture = "none";  // Direction relative to sensor's U/D/L/R axes.
  uint32_t gestureCount = 0, lastGestureMs = 0, lastGoodMs = 0;
  const char* lastHeightGesture = "none";
  uint32_t heightGestureCount = 0, lastHeightGestureMs = 0;
  uint32_t ioErrors = 0, fifoOverflows = 0, sessionTimeouts = 0;
  // Observations of existing transfers only. Historical values retain their
  // timestamps across resets; seen + age must accompany them in diagnostics.
  uint32_t rawSets = 0, acceptedSets = 0, weakSets = 0, saturatedSets = 0;
  uint32_t emptyValidPolls = 0;
  uint8_t lastRaw[4] = {}, lastFifoLevel = 0, lastGStatus = 0, lastGMode = 0;
  bool rawSeen = false, metadataSeen = false, gmodeSeen = false;
  uint32_t lastRawMs = 0, lastMetadataMs = 0, lastGModeMs = 0;
  SessionDiagnostic lastSession;

  void begin() { *this = Apds9960Sensor(); }
  void setHeightGesturesEnabled(bool enabled) { height_.setEnabled(enabled); }
  bool heightArmed() const { return height_.armed(); }
  const char* status() const { return status_; }
  bool fresh(uint32_t now) const {
    return ready && haveHealth_ && uint32_t(now - lastGoodMs) <= 1500;
  }

  void tick(uint32_t now) {
    using namespace optical_detail;
    height_.tick(now);
    // No stale FIFO is allowed to publish after a long scheduler pause.
    const uint32_t sessionLimit = height_.enabled() && height_.armed() ? 8000 : 2000;
    if (session_ && elapsed(now, sessionStartMs_, sessionLimit) &&
        (state_ == State::Poll || state_ == State::Fifo || state_ == State::CheckMode)) {
      ++sessionTimeouts;
      recordSession("timeout", now);
      resetSession();
      status_ = "gesture timeout";
      startClear();
      return;
    }
    switch (state_) {
      case State::Probe:
        if (!read(Address, 0x92, &chipId, 1)) { fail("not found"); return; }
        // 0x9e is also accepted by ESPHome's APDS9960 driver and was read
        // consistently from this board. Keep rejecting all other unknown IDs.
        // https://github.com/esphome/esphome/blob/dev/esphome/components/apds9960/apds9960.cpp
        if (chipId != 0xab && chipId != 0x9c && chipId != 0x9e) {
          fail("unexpected ID"); return;
        }
        present = true;
        configIndex_ = 0;
        state_ = State::Configure;
        status_ = "initializing";
        return;
      case State::Configure: {
        // Register facts from the APDS-9960 datasheet / SparkFun defaults.
        // Lower IR drive (50 mA, no boost) and 14-ms gesture wait suit bring-up
        // on our slow shared bus. Optical range/direction still needs a hand test.
        static const uint8_t config[][2] = {
          {0x80, 0x00}, {0x81, 219}, {0x83, 0xff}, {0x8e, 0x89},
          {0x9d, 0x00}, {0x9e, 0x00}, {0x8d, 0x60}, {0x8f, 0x49},
          {0x90, 0x01}, {0x9f, 0x00}, {0xa0, 40}, {0xa1, 30},
          {0xa2, 0x40}, {0xa3, 0x4c}, {0xa4, 0}, {0xa5, 0},
          {0xa7, 0}, {0xa9, 0}, {0xa6, 0xc9}, {0xaa, 0},
          {0xab, 0x00}  // GIEN=0, GMODE=0; all reserved bits remain zero.
        };
        if (!write8(Address, config[configIndex_][0], config[configIndex_][1])) {
          fail("I2C error"); return;
        }
        if (++configIndex_ == sizeof(config) / sizeof(config[0])) {
          startClear();
        }
        return;
      }
      case State::PowerOn:
        if (!write8(Address, 0x80, 0x0d)) { fail("I2C error"); return; }
        actionMs_ = millis();
        state_ = State::PowerWait;
        return;
      case State::PowerWait:
        if (elapsed(now, actionMs_, 5)) state_ = State::EnableGesture;
        return;
      case State::EnableGesture:
        if (!write8(Address, 0x80, 0x4d)) { fail("I2C error"); return; }
        ready = true;
        lastPollMs_ = millis() - 20;
        state_ = State::Poll;
        status_ = "ready";
        return;
      case State::Poll: {
        if (!elapsed(now, lastPollMs_, 20)) return;
        uint8_t metadata[2];  // GFLVL then GSTATUS, adjacent registers.
        if (!read(Address, 0xae, metadata, 2)) { fail("I2C error"); return; }
        lastPollMs_ = lastGoodMs = millis();
        haveHealth_ = true;
        lastFifoLevel = metadata[0];
        lastGStatus = metadata[1];
        metadataSeen = true;
        lastMetadataMs = lastGoodMs;
        if (!metadata[0] && (metadata[1] & 1)) ++emptyValidPolls;
        if ((metadata[1] & 0x02) || metadata[0] > 32) {
          ++fifoOverflows;
          recordSession("overflow", lastGoodMs);
          resetSession();
          status_ = "FIFO overflow";
          startClear();
          return;
        }
        if (metadata[0] || (metadata[1] & 1)) {
          if (!session_) {
            resetSession();
            session_ = true;
            sessionStartMs_ = millis();
          }
          status_ = "gesture sampling";
          if (metadata[0]) {
            pendingSets_ = metadata[0] < 4 ? metadata[0] : 4;
            state_ = State::Fifo;
          }
        } else {
          // An empty FIFO can occur between samples of a gesture. GMODE,
          // checked in the next bounded tick, distinguishes that from exit.
          if (session_) state_ = State::CheckMode;
          else status_ = "ready";
        }
        return;
      }
      case State::CheckMode: {
        uint8_t mode;
        if (!read(Address, 0xab, &mode, 1)) { fail("I2C error"); return; }
        lastGMode = mode & 1;
        gmodeSeen = true;
        lastGModeMs = millis();
        if (!(mode & 1)) { finishSession(millis()); status_ = "ready"; }
        lastPollMs_ = millis();
        state_ = State::Poll;
        return;
      }
      case State::Fifo: {
        uint8_t bytes[16];
        if (!read(Address, 0xfc, bytes, uint8_t(pendingSets_ * 4))) {
          fail("I2C error"); return;
        }
        for (uint8_t i = 0; i < pendingSets_; ++i) addSample(bytes + i * 4);
        lastGoodMs = millis();
        haveHealth_ = true;
        lastPollMs_ = millis() - 20;  // Next APDS tick checks whether FIFO remains.
        state_ = State::Poll;
        return;
      }
      case State::StopGesture:
        // Stop producers before draining. Do not use GCONF4 bit2: older
        // APDS-9960 datasheets mark it reserved (unlike some other libraries).
        if (!write8(Address, 0x80, 0x00)) { fail("I2C error"); return; }
        state_ = State::ExitGesture;
        return;
      case State::ExitGesture:
        if (!write8(Address, 0xab, 0x00)) { fail("I2C error"); return; }
        actionMs_ = millis();
        state_ = State::WaitExit;
        return;
      case State::WaitExit:
        if (elapsed(now, actionMs_, 40)) state_ = State::DrainCount;
        return;
      case State::DrainCount: {
        if (elapsed(now, clearStartMs_, 750)) { fail("FIFO clear timeout"); return; }
        uint8_t count;
        if (!read(Address, 0xae, &count, 1)) { fail("I2C error"); return; }
        if (count > 32) { fail("invalid FIFO level"); return; }
        if (!count) { state_ = State::PowerOn; return; }
        if (drainChunks_ >= 8) { fail("FIFO stuck"); return; }
        pendingSets_ = count < 4 ? count : 4;
        state_ = State::DrainFifo;
        return;
      }
      case State::DrainFifo: {
        if (elapsed(now, clearStartMs_, 750)) { fail("FIFO clear timeout"); return; }
        uint8_t discarded[16];
        if (!read(Address, 0xfc, discarded, uint8_t(pendingSets_ * 4))) {
          fail("I2C error"); return;
        }
        ++drainChunks_;
        state_ = State::DrainCount;
        return;
      }
      case State::Backoff:
        if (elapsed(now, actionMs_, 3000)) state_ = State::Probe;
        return;
    }
  }

 private:
  static constexpr uint8_t Address = 0x39;
  enum class State : uint8_t {
    Probe, Configure, StopGesture, ExitGesture, WaitExit, DrainCount, DrainFifo,
    PowerOn, PowerWait, EnableGesture, Poll, CheckMode, Fifo, Backoff
  };
  State state_ = State::Probe;
  const char* status_ = "probing";
  uint32_t actionMs_ = 0, lastPollMs_ = 0, sessionStartMs_ = 0, clearStartMs_ = 0;
  uint8_t configIndex_ = 0, pendingSets_ = 0, drainChunks_ = 0;
  bool session_ = false, haveHealth_ = false;
  ApdsHeightGesture height_;
  uint16_t sampleCount_ = 0;
  int16_t firstUd_ = 0, firstLr_ = 0, lastUd_ = 0, lastLr_ = 0;
  uint32_t sessionRawStart_ = 0, sessionAcceptedStart_ = 0;
  uint32_t sessionWeakStart_ = 0, sessionSaturatedStart_ = 0;

  void resetSession() {
    height_.resetSession();
    session_ = false;
    sampleCount_ = pendingSets_ = 0;
    firstUd_ = firstLr_ = lastUd_ = lastLr_ = 0;
    sessionRawStart_ = rawSets;
    sessionAcceptedStart_ = acceptedSets;
    sessionWeakStart_ = weakSets;
    sessionSaturatedStart_ = saturatedSets;
  }
  void recordSession(const char* reason, uint32_t now) {
    if (!session_) return;
    ++lastSession.sequence;
    lastSession.reason = reason;
    lastSession.ageMs = now - sessionStartMs_;
    lastSession.raw = rawSets - sessionRawStart_;
    lastSession.accepted = acceptedSets - sessionAcceptedStart_;
    lastSession.weak = weakSets - sessionWeakStart_;
    lastSession.saturated = saturatedSets - sessionSaturatedStart_;
    lastSession.deltaUd = lastUd_ - firstUd_;
    lastSession.deltaLr = lastLr_ - firstLr_;
  }
  void startClear() {
    ready = false;
    resetSession();
    clearStartMs_ = millis();
    drainChunks_ = 0;
    state_ = State::StopGesture;
  }
  void fail(const char* reason) {
    ++ioErrors;
    recordSession("io_error", millis());
    present = ready = haveHealth_ = false;
    resetSession();
    status_ = reason;
    actionMs_ = millis();
    state_ = State::Backoff;
  }
  void addSample(const uint8_t* sample) {
    // Ignore weak/occluded data; first and last ratios match the basic principle
    // of SparkFun's directional decoder, but accumulate across bounded chunks.
    const int u = sample[0], d = sample[1], l = sample[2], r = sample[3];
    ++rawSets;
    for (uint8_t i = 0; i < 4; ++i) lastRaw[i] = sample[i];
    rawSeen = true;
    lastRawMs = millis();
    const auto heightEvent = height_.sample(lastRawMs, sample);
    if (heightEvent != ApdsHeightGesture::Event::None) {
      lastHeightGesture = heightEvent == ApdsHeightGesture::Event::Near ? "NEAR" : "FAR";
      lastHeightGestureMs = lastRawMs;
      ++heightGestureCount;
    }
    // Saturation is an observation, not a new rejection rule: it can overlap
    // accepted/weak sets. FIFO data discarded by DrainFifo never enters here.
    if (u == 255 || d == 255 || l == 255 || r == 255) ++saturatedSets;
    if (u <= 10 || d <= 10 || l <= 10 || r <= 10) { ++weakSets; return; }
    ++acceptedSets;
    const int16_t ud = int16_t((u - d) * 100 / (u + d));
    const int16_t lr = int16_t((l - r) * 100 / (l + r));
    if (!sampleCount_) { firstUd_ = ud; firstLr_ = lr; }
    lastUd_ = ud; lastLr_ = lr;
    if (sampleCount_ != 0xffff) ++sampleCount_;
  }
  void finishSession(uint32_t now) {
    recordSession("normal", now);
    if (sampleCount_ >= 4 && !height_.claimed()) {
      const int ud = lastUd_ - firstUd_, lr = lastLr_ - firstLr_;
      const int absUd = ud < 0 ? -ud : ud, absLr = lr < 0 ? -lr : lr;
      const char* direction = nullptr;
      if (absUd >= 50 && absUd > absLr) direction = ud < 0 ? "UP" : "DOWN";
      else if (absLr >= 50 && absLr > absUd) direction = lr < 0 ? "LEFT" : "RIGHT";
      if (direction) {
        lastGesture = direction;
        lastGestureMs = now;
        ++gestureCount;
      }
    }
    resetSession();
  }
};

class OpticalSensors {
 public:
  Veml7700Sensor veml;
  Apds9960Sensor apds;
  void begin() { veml.begin(); apds.begin(); vemlTurn_ = true; }
  void tick(uint32_t now) {
    // Independent retries; a missing module does not delay the other one.
    if (vemlTurn_) veml.tick(now); else apds.tick(now);
    vemlTurn_ = !vemlTurn_;
  }
 private:
  bool vemlTurn_ = true;
};
