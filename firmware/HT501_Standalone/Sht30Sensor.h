#pragma once

#include <Arduino.h>
#include <Wire.h>

// Uses the already-configured global Wire bus. No bus setup or logging here.
// Internal pull-ups alone are diagnostic; they do not guarantee a reliable bus.
class Sht30Sensor {
 public:
  bool present = false;
  bool valid = false;
  uint8_t address = 0;
  float temperatureC = 0;
  float humidityRH = 0;
  uint32_t okCount = 0;
  uint32_t ioErrors = 0;
  uint32_t crcErrors = 0;
  uint32_t lastGoodMs = 0;
  uint8_t lastFrame[6]{};

  void begin() {
    present = false;
    valid = false;
    address = 0;
    temperatureC = 0;
    humidityRH = 0;
    okCount = ioErrors = crcErrors = lastGoodMs = 0;
    for (uint8_t& byte : lastFrame) byte = 0;
    probeIndex_ = 0;
    state_ = State::StartProbe;
    status_ = "probing";
  }

  void tick(uint32_t now) {
    switch (state_) {
      case State::StartProbe:
        probeIndex_ = 0;
        tryProbe(now);
        break;

      case State::ReadStatus: {
        if (!elapsed(now, actionMs_, 2)) return;
        uint8_t bytes[3];
        if (!readBytes(probeAddress(), bytes, sizeof(bytes))) {
          ++ioErrors;
          status_ = "I2C error";
        } else if (crc8(bytes, 2) != bytes[2]) {
          ++crcErrors;
          status_ = "CRC error";
        } else {
          address = probeAddress();
          present = true;
          status_ = "ready";
          lastMeasureMs_ = now - kMeasureIntervalMs;
          state_ = State::Idle;
          return;
        }
        ++probeIndex_;
        tryProbe(now);
        break;
      }

      case State::Idle:
        if (!elapsed(now, lastMeasureMs_, kMeasureIntervalMs)) return;
        lastMeasureMs_ = now;
        // High repeatability, single shot, clock stretching disabled.
        if (!writeCommand(address, 0x2400)) {
          ++ioErrors;
          backoff(now, "I2C error");
          return;
        }
        // Wire is synchronous: start the conversion wait AFTER the command.
        actionMs_ = millis();
        state_ = State::ReadMeasurement;
        status_ = "measuring";
        break;

      case State::ReadMeasurement: {
        if (!elapsed(now, actionMs_, 25)) return;
        uint8_t bytes[6];
        if (!readBytes(address, bytes, sizeof(bytes))) {
          ++ioErrors;
          backoff(now, "I2C error");
          return;
        }
        // Publish neither value until BOTH checksums have passed.
        if (crc8(bytes, 2) != bytes[2] || crc8(bytes + 3, 2) != bytes[5]) {
          ++crcErrors;
          backoff(now, "CRC error");
          return;
        }
        const uint16_t rawT = (uint16_t(bytes[0]) << 8) | bytes[1];
        const uint16_t rawRH = (uint16_t(bytes[3]) << 8) | bytes[4];
        temperatureC = -45.0f + 175.0f * rawT / 65535.0f;
        humidityRH = 100.0f * rawRH / 65535.0f;
        for (uint8_t i = 0; i < sizeof(lastFrame); ++i) lastFrame[i] = bytes[i];
        lastGoodMs = now;
        ++okCount;
        valid = true;
        present = true;
        status_ = "ok";
        state_ = State::Idle;
        break;
      }

      case State::Backoff:
        if (!elapsed(now, actionMs_, kRetryIntervalMs)) return;
        probeIndex_ = 0;
        status_ = "probing";
        tryProbe(now);
        break;
    }
  }

  bool fresh(uint32_t now) const {
    return valid && uint32_t(now - lastGoodMs) <= 5000;
  }

  const char* status() const { return status_; }

 private:
  enum class State : uint8_t {
    StartProbe,
    ReadStatus,
    Idle,
    ReadMeasurement,
    Backoff
  };

  static constexpr uint32_t kMeasureIntervalMs = 1000;
  static constexpr uint32_t kRetryIntervalMs = 5000;
  State state_ = State::StartProbe;
  uint8_t probeIndex_ = 0;
  uint32_t actionMs_ = 0;
  uint32_t lastMeasureMs_ = 0;
  const char* status_ = "not started";

  static bool elapsed(uint32_t now, uint32_t since, uint32_t interval) {
    return uint32_t(now - since) >= interval;
  }

  uint8_t probeAddress() const { return uint8_t(0x44 + probeIndex_); }

  void tryProbe(uint32_t now) {
    // At most two command attempts per probe cycle; never scan the whole bus.
    while (probeIndex_ < 2) {
      if (writeCommand(probeAddress(), 0xF32D)) {
        // The command itself can take several milliseconds on a slow bus.
        actionMs_ = millis();
        state_ = State::ReadStatus;
        status_ = "probing";
        return;
      }
      // Includes NACKs during discovery, not just failed measurements.
      ++ioErrors;
      ++probeIndex_;
    }
    backoff(now, "not found");
  }

  void backoff(uint32_t now, const char* reason) {
    valid = false;
    present = false;
    address = 0;
    // Keep the last accepted values and frame for diagnostics.
    status_ = reason;
    actionMs_ = now;
    state_ = State::Backoff;
  }

  static bool writeCommand(uint8_t addr, uint16_t command) {
    Wire.beginTransmission(addr);
    Wire.write(uint8_t(command >> 8));
    Wire.write(uint8_t(command));
    return Wire.endTransmission(true) == 0;
  }

  static bool readBytes(uint8_t addr, uint8_t* bytes, size_t count) {
    const size_t received = Wire.requestFrom(addr, count, true);
    if (received != count || Wire.available() < int(count)) {
      while (Wire.available()) Wire.read();
      return false;
    }
    for (size_t i = 0; i < count; ++i) bytes[i] = uint8_t(Wire.read());
    return true;
  }

  static uint8_t crc8(const uint8_t* bytes, size_t count) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < count; ++i) {
      crc ^= bytes[i];
      for (uint8_t bit = 0; bit < 8; ++bit) {
        crc = (crc & 0x80) ? uint8_t((crc << 1) ^ 0x31) : uint8_t(crc << 1);
      }
    }
    return crc;
  }
};
