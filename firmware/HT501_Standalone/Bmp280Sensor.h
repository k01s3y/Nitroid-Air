#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

// Shared I2C bus. Call tick() between S8 transactions.
// BMP280 only: ID 0x60 is a BME280 and is deliberately not treated as a BMP280.
// Compensation follows Bosch BST-BMP280-DS001-26, section 8.1.
class Bmp280Sensor {
 public:
  bool present = false, valid = false;
  uint8_t address = 0, chipId = 0;
  float pressurePa = 0, temperatureC = 0;
  uint32_t okCount = 0, ioErrors = 0, lastGoodMs = 0;
  uint8_t lastFrame[6]{}, calibration[24]{};

  void begin() {
    present = valid = false;
    address = chipId = 0;
    pressurePa = temperatureC = 0;
    okCount = ioErrors = lastGoodMs = 0;
    memset(lastFrame, 0, sizeof(lastFrame));
    memset(calibration, 0, sizeof(calibration));
    probeIndex_ = 0;
    state_ = State::Probe;
    status_ = "probing";
  }

  void tick(uint32_t now) {
    switch (state_) {
      case State::Probe: {
        const uint8_t candidate = uint8_t(0x76 + probeIndex_);
        uint8_t id = 0;
        if (!readRegisters(candidate, 0xD0, &id, 1)) {
          ++ioErrors;
        } else {
          address = candidate;
          chipId = id;
          if (id == 0x58) {
            present = true;
            actionMs_ = millis();
            lastStatusMs_ = actionMs_;
            state_ = State::WaitNvm;
            status_ = "initializing";
            return;
          }
        }
        if (++probeIndex_ == 2) {
          backoff(now, chipId == 0x60 ? "BME280 unsupported" :
                       (chipId ? "unexpected ID" : "not found"));
        }
        break;
      }
      case State::WaitNvm:
        if (waitReady(now, 0x01, 200, "NVM timeout")) state_ = State::ReadCalibration;
        break;
      case State::ReadCalibration:
        if (!readRegisters(address, 0x88, calibration, sizeof(calibration))) {
          ioFailure(now);
        } else if (!validCalibration(calibration)) {
          backoff(now, "invalid calibration");
        } else {
          state_ = State::Sleep;
        }
        break;
      case State::Sleep:
        // A MCU restart need not power-cycle the sensor. Enter sleep before
        // changing config; an existing conversion may still need to finish.
        if (!writeRegister(0xF4, 0x00)) {
          ioFailure(now);
        } else {
          actionMs_ = lastStatusMs_ = millis();
          state_ = State::WaitSleep;
        }
        break;
      case State::WaitSleep:
        if (waitReady(now, 0x09, 200, "sleep timeout")) state_ = State::Configure;
        break;
      case State::Configure:
        // No IIR filter; SPI three-wire disabled. Standby is unused in forced mode.
        if (!writeRegister(0xF5, 0x00)) {
          ioFailure(now);
        } else {
          lastMeasureMs_ = millis() - kIntervalMs;
          state_ = State::Idle;
          status_ = "ready";
        }
        break;
      case State::Idle:
        if (!elapsed(now, lastMeasureMs_, kIntervalMs)) return;
        // Temperature x2, pressure x16, forced mode. Maximum conversion time
        // is below 55 ms; do not block the loop while the sensor converts.
        if (!writeRegister(0xF4, 0x55)) {
          ioFailure(now);
        } else {
          actionMs_ = lastStatusMs_ = lastMeasureMs_ = millis();
          state_ = State::WaitMeasurement;
          status_ = "measuring";
        }
        break;
      case State::WaitMeasurement:
        if (!elapsed(now, actionMs_, 55)) return;
        if (waitReady(now, 0x09, 200, "conversion timeout"))
          state_ = State::ReadMeasurement;
        break;
      case State::ReadMeasurement: {
        uint8_t raw[6];
        float newT = 0, newP = 0;
        if (!readRegisters(address, 0xF7, raw, sizeof(raw))) {
          ioFailure(now);
        } else if (!compensateSample(calibration, raw, newT, newP)) {
          backoff(now, "invalid sample");
        } else {
          memcpy(lastFrame, raw, sizeof(lastFrame));
          temperatureC = newT;
          pressurePa = newP;
          lastGoodMs = millis();
          ++okCount;
          present = valid = true;
          state_ = State::Idle;
          status_ = "ok";
        }
        break;
      }
      case State::Backoff:
        if (!elapsed(now, actionMs_, 5000)) return;
        probeIndex_ = 0;
        address = chipId = 0;
        state_ = State::Probe;
        status_ = "probing";
        break;
    }
  }

  bool fresh(uint32_t now) const {
    return valid && uint32_t(now - lastGoodMs) < 5000;
  }
  const char* status() const { return status_; }

  // Pure calculation for independently checking captured raw data.
  // Outputs are published only when BOTH values are finite and in chip range.
  static bool compensateSample(const uint8_t* cal, const uint8_t* raw,
                               float& temperature, float& pressure) {
    if (!validCalibration(cal)) return false;
    const uint32_t adcP = (uint32_t(raw[0]) << 12) |
                          (uint32_t(raw[1]) << 4) | (raw[2] >> 4);
    const uint32_t adcT = (uint32_t(raw[3]) << 12) |
                          (uint32_t(raw[4]) << 4) | (raw[5] >> 4);
    if (adcP == 0x80000 || adcT == 0x80000) return false;
    const double t1 = unsigned16(cal), t2 = signed16(cal + 2), t3 = signed16(cal + 4);
    const double tLinear = double(adcT) / 16384.0 - t1 / 1024.0;
    const double tSquared = double(adcT) / 131072.0 - t1 / 8192.0;
    const double fine = tLinear * t2 + tSquared * tSquared * t3;
    const double degrees = fine / 5120.0;
    if (!isfinite(degrees) || degrees < -40.0 || degrees > 85.0) return false;
    // Match the datasheet's integer t_fine passed from T to pressure.
    const double u = double(int32_t(fine)) / 2.0 - 64000.0;
    const double p1 = unsigned16(cal + 6), p2 = signed16(cal + 8);
    const double p3 = signed16(cal + 10), p4 = signed16(cal + 12);
    const double p5 = signed16(cal + 14), p6 = signed16(cal + 16);
    const double p7 = signed16(cal + 18), p8 = signed16(cal + 20), p9 = signed16(cal + 22);
    const double bias = (u * u * p6 / 32768.0 + 2.0 * u * p5) / 4.0 + p4 * 65536.0;
    const double gain = (1.0 + (p3 * u * u / 524288.0 + p2 * u) /
                        524288.0 / 32768.0) * p1;
    if (!isfinite(gain) || gain == 0.0) return false;
    const double estimate = (1048576.0 - double(adcP) - bias / 4096.0) * 6250.0 / gain;
    const double pascals = estimate + (p9 * estimate * estimate / 2147483648.0 +
                                     p8 * estimate / 32768.0 + p7) / 16.0;
    if (!isfinite(pascals) || pascals < 30000.0 || pascals > 110000.0) return false;
    temperature = float(degrees);
    pressure = float(pascals);
    return true;
  }

 private:
  enum class State : uint8_t { Probe, WaitNvm, ReadCalibration, Sleep, WaitSleep,
                              Configure, Idle, WaitMeasurement, ReadMeasurement, Backoff };
  static constexpr uint32_t kIntervalMs = 1000;
  State state_ = State::Probe;
  uint8_t probeIndex_ = 0;
  uint32_t actionMs_ = 0, lastStatusMs_ = 0, lastMeasureMs_ = 0;
  const char* status_ = "not started";

  static bool elapsed(uint32_t now, uint32_t since, uint32_t interval) {
    return uint32_t(now - since) >= interval;
  }
  static uint16_t unsigned16(const uint8_t* p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
  }
  static int32_t signed16(const uint8_t* p) {
    const uint16_t value = unsigned16(p);
    return value < 0x8000 ? int32_t(value) : int32_t(value) - 65536;
  }
  static bool validCalibration(const uint8_t* p) {
    bool allZero = true, allOne = true;
    for (size_t i = 0; i < 24; ++i) {
      allZero &= p[i] == 0;
      allOne &= p[i] == 0xFF;
    }
    return !allZero && !allOne && unsigned16(p + 6) != 0;
  }
  void backoff(uint32_t now, const char* reason) {
    present = valid = false;
    actionMs_ = now;
    state_ = State::Backoff;
    status_ = reason;
  }
  void ioFailure(uint32_t now) { ++ioErrors; backoff(now, "I2C error"); }
  bool waitReady(uint32_t now, uint8_t mask, uint32_t timeout, const char* reason) {
    if (!elapsed(now, lastStatusMs_, 3)) return false;
    lastStatusMs_ = now;
    uint8_t value;
    if (!readRegisters(address, 0xF3, &value, 1)) { ioFailure(now); return false; }
    if ((value & mask) == 0) return true;
    if (elapsed(millis(), actionMs_, timeout)) backoff(millis(), reason);
    return false;
  }
  bool writeRegister(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(address);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission(true) == 0;
  }
  static bool readRegisters(uint8_t addr, uint8_t reg, uint8_t* data, size_t size) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    const size_t received = Wire.requestFrom(addr, size, true);
    if (received != size || Wire.available() < int(size)) {
      while (Wire.available()) Wire.read();
      return false;
    }
    for (size_t i = 0; i < size; ++i) data[i] = uint8_t(Wire.read());
    return true;
  }
};
