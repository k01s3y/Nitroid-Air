#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <cmath>
#include "src/sgp41/sensirion_gas_index_algorithm.h"

// SGP41 only, address 0x59, on the already-configured shared Wire bus.
// At most one bounded Wire transaction per tick; no delay() or general-call reset.
// Call at least every 500 ms during conditioning. The 9 s transition reserves
// 1 s of the datasheet's absolute 10 s conditioning limit for scheduler jitter.
// Serial + self-test + a CRC-checked TWO-word 0x2619 response are required:
// an address ACK alone (including an SGP40 at the same address) is not readiness.
class Sgp41Sensor {
 public:
  bool present = false;
  bool ready = false;
  bool conditioning = false;
  bool compensated = false;
  bool vocValid = false;
  bool noxValid = false;
  uint16_t vocIndex = 0;
  uint16_t noxIndex = 0;
  uint16_t rawVoc = 0;
  uint16_t rawNox = 0;
  uint16_t serial[3]{};
  uint16_t selfTestResult = 0;
  uint32_t lastGoodMs = 0;
  uint32_t okCount = 0;
  uint32_t ioErrors = 0;
  uint32_t crcErrors = 0;
  uint32_t invalidRawCount = 0;
  uint32_t sampleGapCount = 0;
  uint32_t algorithmResetCount = 0;

  void begin() {
    present = ready = conditioning = compensated = false;
    vocValid = noxValid = false;
    vocIndex = noxIndex = rawVoc = rawNox = selfTestResult = 0;
    serial[0] = serial[1] = serial[2] = 0;
    lastGoodMs = okCount = ioErrors = crcErrors = invalidRawCount = 0;
    sampleGapCount = algorithmResetCount = 0;
    rawValid_ = haveProcessed_ = pendingCompensated_ = heaterMayBeOn_ = false;
    stopAttempted_ = false;
    failedStarts_ = consecutiveErrors_ = 0;
    GasIndexAlgorithm_init(&voc_, GasIndexAlgorithm_ALGORITHM_TYPE_VOC);
    GasIndexAlgorithm_init(&nox_, GasIndexAlgorithm_ALGORITHM_TYPE_NOX);
    state_ = State::StartOff;
    status_ = "starting";
  }

  void tick(uint32_t now, float temperatureC, float humidityRH,
            bool compensationValid) {
    // Keep diagnostic numbers, but never let a stalled scheduler show them as
    // current. A new accepted sample is required to restore validity.
    if (rawValid_ && uint32_t(now - lastGoodMs) > kFreshMs) {
      invalidate();
      status_ = "stale";
    }
    if (conditioning && state_ != State::FaultOff &&
        uint32_t(now - conditioningStartMs_) >= kConditionMs) {
      // Do not count successful replies or extend conditioning after a retry.
      // If the scheduler is severely late, stop instead of restarting a cycle.
      if (uint32_t(now - conditioningStartMs_) >= 9750) {
        failStartup(now, "conditioning timeout");
        stopForFault(now);  // One transaction; the heater must be stopped first.
        return;
      }
      conditioning = false;
      nextMeasureMs_ = now;
      state_ = State::Measure;
      status_ = "warmup";
    }

    switch (state_) {
      case State::StartOff:
        // Also covers ESP-only reset while the independently-powered SGP41
        // might still be measuring. Never condition without a confirmed idle.
        if (!command(0x3615)) {
          ++ioErrors;
          present = false;
          status_ = "missing";
          backoff(now);
          return;
        }
        heaterMayBeOn_ = false;
        actionMs_ = millis();
        state_ = State::SerialCommand;
        return;

      case State::SerialCommand:
        if (uint32_t(now - actionMs_) < 1) return;
        if (!command(0x3682)) {
          ++ioErrors;
          present = false;
          failStartup(now, "I2C error");
          return;
        }
        actionMs_ = millis();
        state_ = State::SerialRead;
        return;

      case State::SerialRead: {
        if (uint32_t(now - actionMs_) < 1) return;
        uint16_t words[3];
        if (!readWords(words, 3)) { failStartup(now, status_); return; }
        for (uint8_t i = 0; i < 3; ++i) serial[i] = words[i];
        present = true;
        state_ = State::SelfTestCommand;
        return;
      }

      case State::SelfTestCommand:
        if (!command(0x280E)) {
          ++ioErrors;
          present = false;
          failStartup(now, "I2C error");
          return;
        }
        actionMs_ = millis();
        state_ = State::SelfTestRead;
        return;

      case State::SelfTestRead: {
        if (uint32_t(now - actionMs_) < 320) return;
        uint16_t result;
        if (!readWords(&result, 1)) { failStartup(now, status_); return; }
        selfTestResult = result;
        // Datasheet table 15: only bits 0 (VOC) and 1 (NOx) are defined.
        if (result & 0x0003) { failStartup(now, "self-test failed"); return; }
        resetAlgorithms();
        state_ = State::Condition;
        return;
      }

      case State::Condition:
        if (!conditioning) {
          if (failedStarts_ >= kMaxFailedStarts) {
            status_ = "startup failed";
            state_ = State::Halted;
            return;
          }
          ++failedStarts_;
          conditioning = true;
          // Anchor before the synchronous bus write, never after a retry.
          conditioningStartMs_ = now;
          nextConditionMs_ = now;
        }
        if (!due(now, nextConditionMs_)) return;
        heaterMayBeOn_ = true;
        if (!command(0x2612, true, 0x8000, 0x6666)) {
          ++ioErrors;
          present = false;
          failStartup(now, "I2C error");
          return;
        }
        nextConditionMs_ += kSampleMs;
        // Skip missed conditioning polls; do not make a catch-up burst.
        if (due(millis(), nextConditionMs_)) nextConditionMs_ = millis() + kSampleMs;
        actionMs_ = millis();
        state_ = State::ConditionRead;
        status_ = "conditioning";
        return;

      case State::ConditionRead: {
        if (uint32_t(now - actionMs_) < 50) return;
        uint16_t discarded;
        if (!readWords(&discarded, 1)) { failStartup(now, status_); return; }
        // Neither the single conditioning word nor a stale held value is ever
        // fed into either gas-index algorithm.
        state_ = State::Condition;
        return;
      }

      case State::Measure: {
        if (!due(now, nextMeasureMs_)) return;
        if (uint32_t(now - nextMeasureMs_) > kScheduleSlackMs) {
          ++sampleGapCount;
        }
        // Anchor to the scheduled time, not read completion; the 50 ms wait
        // and 10 kHz bus overhead must not accumulate into the 1 s cadence.
        nextMeasureMs_ += kSampleMs;
        // A whole missed interval is dropped, not replayed. Sub-second bus
        // jitter keeps the original phase; no burst follows a multi-second gap.
        if (due(now, nextMeasureMs_)) nextMeasureMs_ = now + kSampleMs;
        pendingCompensated_ = compensationValid && std::isfinite(temperatureC) &&
                              std::isfinite(humidityRH);
        uint16_t rh = 0x8000, t = 0x6666;
        if (pendingCompensated_) {
          rh = encode(clamp(humidityRH, 0.0f, 100.0f) * 65535.0f / 100.0f);
          t = encode((clamp(temperatureC, -45.0f, 130.0f) + 45.0f) * 65535.0f / 175.0f);
        }
        heaterMayBeOn_ = true;
        if (!command(0x2619, true, rh, t)) {
          ++ioErrors;
          present = false;
          measurementFailed(now, "I2C error");
          return;
        }
        actionMs_ = millis();
        state_ = State::MeasureRead;
        return;
      }

      case State::MeasureRead: {
        if (uint32_t(now - actionMs_) < 50) return;
        // UART work may defer this read by hundreds of ms. Keep its conversion
        // timestamp rather than relabelling it as measured at read completion.
        if (uint32_t(now - actionMs_) > kMaxReadDelayMs) {
          ++sampleGapCount;
          measurementFailed(now, "stale");
          return;
        }
        uint16_t words[2];
        if (!readWords(words, 2)) { measurementFailed(now, status_); return; }
        // The official algorithm ignores 0 and >=65000 and can otherwise keep
        // its previous index. Treat those samples as invalid instead.
        if (!words[0] || words[0] >= 65000 || !words[1] || words[1] >= 65000) {
          ++invalidRawCount;
          measurementFailed(now, "invalid raw");
          return;
        }
        const uint32_t sampleMs = actionMs_ + 50;
        if (haveProcessed_ && uint32_t(sampleMs - lastGoodMs) > kAlgorithmGapMs) {
          ++sampleGapCount;
          resetAlgorithms();
        }
        int32_t voc = 0, nox = 0;
        GasIndexAlgorithm_process(&voc_, words[0], &voc);
        GasIndexAlgorithm_process(&nox_, words[1], &nox);
        rawVoc = words[0]; rawNox = words[1];
        vocIndex = uint16_t(voc); noxIndex = uint16_t(nox);
        vocValid = voc > 0 && voc <= 500;
        noxValid = nox > 0 && nox <= 500;
        compensated = pendingCompensated_;
        rawValid_ = haveProcessed_ = ready = present = true;
        lastGoodMs = sampleMs;
        ++okCount;
        failedStarts_ = consecutiveErrors_ = 0;
        state_ = State::Measure;
        status_ = vocValid && noxValid ? "ok" : "warmup";
        return;
      }

      case State::FaultOff:
        stopForFault(now);
        return;

      case State::Backoff:
        if (uint32_t(now - actionMs_) < kRetryMs) return;
        state_ = State::StartOff;
        return;

      case State::Halted:
        return;  // begin()/power cycle required after three failed heated starts.
    }
  }

  // Raw-frame freshness; callers must additionally check vocValid/noxValid
  // before showing an index. During the algorithm blackout indices are zero.
  bool fresh(uint32_t now) const {
    return ready && rawValid_ && uint32_t(now - lastGoodMs) <= kFreshMs;
  }
  const char* status() const { return status_; }
  // Long UART diagnostics/calibration must wait until this is false. A failed
  // heater-off write keeps safety service active; it never enters 5 s backoff.
  bool startupSafetyBusy() const { return conditioning || state_ == State::FaultOff; }

 private:
  enum class State : uint8_t {
    StartOff, SerialCommand, SerialRead, SelfTestCommand, SelfTestRead,
    Condition, ConditionRead, Measure, MeasureRead, FaultOff, Backoff, Halted
  };
  static constexpr uint8_t kAddress = 0x59;
  static constexpr uint8_t kMaxFailedStarts = 3;
  static constexpr uint32_t kSampleMs = 1000;
  static constexpr uint32_t kConditionMs = 9000;
  static constexpr uint32_t kScheduleSlackMs = 250;
  static constexpr uint32_t kMaxReadDelayMs = 1500;
  static constexpr uint32_t kAlgorithmGapMs = 10000;
  static constexpr uint32_t kFreshMs = 2500;
  static constexpr uint32_t kRetryMs = 5000;
  State state_ = State::StartOff;
  const char* status_ = "not started";
  GasIndexAlgorithmParams voc_{}, nox_{};
  bool rawValid_ = false, haveProcessed_ = false, pendingCompensated_ = false;
  bool heaterMayBeOn_ = false;
  bool stopAttempted_ = false;
  uint8_t failedStarts_ = 0, consecutiveErrors_ = 0;
  uint32_t actionMs_ = 0, conditioningStartMs_ = 0;
  uint32_t nextConditionMs_ = 0, nextMeasureMs_ = 0;

  static bool due(uint32_t now, uint32_t deadline) {
    return int32_t(now - deadline) >= 0;
  }
  static float clamp(float v, float low, float high) {
    return v < low ? low : (v > high ? high : v);
  }
  static uint16_t encode(float v) { return uint16_t(v + 0.5f); }
  void invalidate() {
    rawValid_ = vocValid = noxValid = compensated = false;
  }
  void resetAlgorithms() {
    GasIndexAlgorithm_reset(&voc_);
    GasIndexAlgorithm_reset(&nox_);
    ++algorithmResetCount;
    haveProcessed_ = false;
    invalidate();
  }
  void backoff(uint32_t now) {
    ready = conditioning = false;
    invalidate();
    actionMs_ = now;
    state_ = State::Backoff;
  }
  void failStartup(uint32_t now, const char* reason) {
    resetAlgorithms();
    status_ = reason;
    ready = false;
    if (heaterMayBeOn_) {
      stopAttempted_ = false;
      state_ = State::FaultOff;
    }
    else backoff(now);
  }
  void stopForFault(uint32_t now) {
    // Keep retrying STOP, never restart conditioning while heater state is
    // unknown. A failed transfer cannot guarantee the physical heater is off.
    if (stopAttempted_ && uint32_t(now - actionMs_) < 100) return;
    stopAttempted_ = true;
    if (!command(0x3615)) {
      ++ioErrors;
      present = false;
      actionMs_ = millis();
      state_ = State::FaultOff;
      return;
    }
    heaterMayBeOn_ = conditioning = false;
    if (failedStarts_ >= kMaxFailedStarts) {
      status_ = "startup failed";
      state_ = State::Halted;
      return;
    }
    backoff(now);
  }
  void measurementFailed(uint32_t now, const char* reason) {
    // The 1 s algorithm model is approximate during a short communication gap.
    // Preserve adaptation, feed nothing for the missing frame, and make the UI
    // unavailable until a new valid frame arrives. Reset only for a >10 s gap
    // or an actual heater restart, otherwise occasional S8 timeouts could keep
    // both indices in their startup blackout forever.
    invalidate();
    ready = false;
    status_ = reason;
    if (++consecutiveErrors_ >= 3 || failedStarts_ != 0) {
      failStartup(now, reason);
    } else {
      // Recover ordinary missing/CRC frames in normal measurement mode. Do not
      // recondition an already-hot sensor merely because an index was reset.
      state_ = State::Measure;
    }
  }
  static uint8_t crc8(const uint8_t* bytes) {
    uint8_t crc = 0xff;
    for (uint8_t i = 0; i < 2; ++i) {
      crc ^= bytes[i];
      for (uint8_t bit = 0; bit < 8; ++bit)
        crc = (crc & 0x80) ? uint8_t((crc << 1) ^ 0x31) : uint8_t(crc << 1);
    }
    return crc;
  }
  static void writeWord(uint16_t word) {
    const uint8_t bytes[2] = {uint8_t(word >> 8), uint8_t(word)};
    Wire.write(bytes[0]); Wire.write(bytes[1]); Wire.write(crc8(bytes));
  }
  static bool command(uint16_t cmd, bool params = false, uint16_t rh = 0,
                      uint16_t temperature = 0) {
    Wire.beginTransmission(kAddress);
    Wire.write(uint8_t(cmd >> 8)); Wire.write(uint8_t(cmd));
    if (params) { writeWord(rh); writeWord(temperature); }
    return Wire.endTransmission(true) == 0;
  }
  bool readWords(uint16_t* words, uint8_t count) {
    uint8_t bytes[9];
    const size_t size = size_t(count) * 3;
    const size_t received = Wire.requestFrom(kAddress, size, true);
    if (received != size || Wire.available() < int(size)) {
      while (Wire.available()) Wire.read();
      ++ioErrors;
      present = false;
      status_ = "I2C error";
      return false;
    }
    for (size_t i = 0; i < size; ++i) bytes[i] = uint8_t(Wire.read());
    for (uint8_t i = 0; i < count; ++i) {
      if (crc8(bytes + i * 3) != bytes[i * 3 + 2]) {
        ++crcErrors;
        status_ = "CRC error";
        return false;
      }
    }
    for (uint8_t i = 0; i < count; ++i)
      words[i] = (uint16_t(bytes[i * 3]) << 8) | bytes[i * 3 + 1];
    return true;
  }
};
