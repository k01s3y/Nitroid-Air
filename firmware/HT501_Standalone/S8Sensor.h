#pragma once

#include <Arduino.h>
#include <HardwareSerial.h>
#include <stdio.h>
#include <string.h>

// Senseair S8 Residential. Read CO2 over a preconfigured UART.
// No calibration, ABC, or other write commands are issued by this class.
class S8Sensor {
 public:
  explicit S8Sensor(HardwareSerial& serial) : uart_(serial) {}

  bool valid = false;
  uint16_t ppm = 0;
  uint32_t okCount = 0;
  uint32_t crcErrors = 0;
  uint32_t timeouts = 0;
  uint32_t protocolErrors = 0;
  uint32_t lastGoodMs = 0;
  uint32_t requestCount = 0;
  uint8_t lastFrame[7]{};
  uint32_t rxByteCount = 0;
  uint32_t discardedBytes = 0;
  uint32_t rxCaptureCount = 0;
  uint8_t lastRx[32]{};
  size_t lastRxLength = 0;
  uint8_t lastRequest[8]{};
  size_t lastRequestLength = 0;

  void begin() {
    valid = false;
    ppm = 0;
    okCount = crcErrors = timeouts = protocolErrors = 0;
    lastGoodMs = requestCount = 0;
    rxByteCount = discardedBytes = rxCaptureCount = 0;
    lastRxLength = lastRequestLength = 0;
    activeFunction_ = nextFunction_ = 0x44;
    consecutiveFailures_ = 0;
    memset(lastFrame, 0, sizeof(lastFrame));
    rxLength_ = 0;
    inFlight_ = false;
    started_ = true;
    lastPollMs_ = millis() - kPollMs;
    setStatus("ready");
  }

  void tick(uint32_t now) {
    if (!started_) return;

    if (valid && static_cast<uint32_t>(now - lastGoodMs) >= kStaleMs) {
      invalidate("stale");
    }

    if (inFlight_) {
      // Bound both storage and work per tick, even on a noisy UART.
      size_t budget = kRxCapacity;
      while (budget-- != 0 && uart_.available() > 0) {
        const int value = uart_.read();
        if (value < 0) break;
        ++rxByteCount;
        if (rxLength_ == kRxCapacity) {
          failProtocol("RX overflow");
          return;
        }
        rx_[rxLength_++] = static_cast<uint8_t>(value);
        lastRxMs_ = now;
      }

      // Consume an already-buffered complete response BEFORE applying a
      // wall-clock timeout: another task may have delayed this tick.
      // Exact lengths, function, byte count and CRC remain mandatory.
      if (uart_.available() == 0 && (completeBurst() ||
          (rxLength_ != 0 && static_cast<uint32_t>(now - lastRxMs_) >= kFrameGapMs))) {
        parseBurst(now);
        if (!inFlight_) return;
      }
      if (static_cast<uint32_t>(now - requestMs_) >= kResponseMs) {
        ++timeouts;
        captureRx();
        finishError("timeout");
      }
      return;
    }

    if (static_cast<uint32_t>(now - lastPollMs_) < kPollMs) return;
    lastPollMs_ = now;

    // Bytes from an earlier transaction cannot satisfy a new request.
    size_t drainBudget = kDrainBudget;
    while (drainBudget-- != 0 && uart_.available() > 0) {
      if (uart_.read() < 0) break;
      ++discardedBytes;
    }
    if (uart_.available() > 0) {
      failProtocol("UART noise");
      return;
    }

    rxLength_ = 0;
    activeFunction_ = nextFunction_;
    lastRequestLength = requestLength();
    memcpy(lastRequest, request(), lastRequestLength);
    requestMs_ = now;
    inFlight_ = true;
    ++requestCount;
    setStatus("waiting");
    if (uart_.write(request(), requestLength()) != requestLength()) {
      failProtocol("UART TX error");
    }
  }

  bool fresh(uint32_t now) const {
    return valid && static_cast<uint32_t>(now - lastGoodMs) < kStaleMs;
  }

  const char* status() const { return status_; }
  uint8_t requestedFunction() const { return activeFunction_; }
  bool busy() const { return inFlight_; }

 private:
  static constexpr uint32_t kPollMs = 2000;
  static constexpr uint32_t kResponseMs = 500;
  static constexpr uint32_t kStaleMs = 5000;
  static constexpr uint32_t kFrameGapMs = 8;
  static constexpr size_t kRxCapacity = 32;
  static constexpr size_t kDrainBudget = 512;

  HardwareSerial& uart_;
  uint8_t rx_[kRxCapacity]{};
  size_t rxLength_ = 0;
  bool started_ = false;
  bool inFlight_ = false;
  uint32_t lastPollMs_ = 0;
  uint32_t requestMs_ = 0;
  uint32_t lastRxMs_ = 0;
  char status_[32] = "not started";
  uint8_t activeFunction_ = 0x44;
  uint8_t nextFunction_ = 0x44;
  uint8_t consecutiveFailures_ = 0;

  const uint8_t* request() const {
    static const uint8_t legacy[] = {
        0xFE, 0x44, 0x00, 0x08, 0x02, 0x9F, 0x25};
    static const uint8_t standard[] = {
        0xFE, 0x04, 0x00, 0x03, 0x00, 0x01, 0xD5, 0xC5};
    return activeFunction_ == 0x44 ? legacy : standard;
  }

  size_t requestLength() const { return activeFunction_ == 0x44 ? 7 : 8; }

  void captureRx() {
    lastRxLength = rxLength_;
    memcpy(lastRx, rx_, rxLength_);
    ++rxCaptureCount;
  }

  bool completeBurst() const {
    size_t offset = 0;
    if (rxLength_ >= requestLength() && memcmp(rx_, request(), requestLength()) == 0)
      offset = requestLength();
    const size_t length = rxLength_ - offset;
    if (offset && length == 0) return true;  // Echo alone: discard and keep waiting.
    const uint8_t* frame = rx_ + offset;
    return (length == 7 && frame[0] == 0xFE && frame[1] == activeFunction_ && frame[2] == 2) ||
           (length == 5 && frame[0] == 0xFE && frame[1] == uint8_t(activeFunction_ | 0x80));
  }

  static uint16_t crc16(const uint8_t* data, size_t length) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
      crc ^= data[i];
      for (uint8_t bit = 0; bit < 8; ++bit) {
        crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U)
                         : static_cast<uint16_t>(crc >> 1);
      }
    }
    return crc;
  }

  static bool crcValid(const uint8_t* frame, size_t length) {
    if (length < 2) return false;
    const uint16_t received = static_cast<uint16_t>(frame[length - 2]) |
        (static_cast<uint16_t>(frame[length - 1]) << 8);
    return crc16(frame, length - 2) == received;
  }

  void setStatus(const char* value) {
    snprintf(status_, sizeof(status_), "%s", value);
  }

  void invalidate(const char* reason) {
    valid = false;
    ppm = 0;
    setStatus(reason);
  }

  void finishError(const char* reason) {
    inFlight_ = false;
    rxLength_ = 0;
    invalidate(reason);
    // Both candidates read CO2 only. After three failures try the other
    // documented read command; once a reply is valid, keep that command.
    if (++consecutiveFailures_ >= 3) {
      nextFunction_ = activeFunction_ == 0x44 ? 0x04 : 0x44;
      consecutiveFailures_ = 0;
    }
  }

  void failProtocol(const char* reason) {
    ++protocolErrors;
    finishError(reason);
  }

  void parseBurst(uint32_t now) {
    captureRx();
    size_t offset = 0;
    // An adapter may echo the exact request. It is not a CO2 response:
    // request byte 2 is 00, while the response byte count must be 02.
    if (rxLength_ >= requestLength() &&
        memcmp(rx_, request(), requestLength()) == 0) {
      offset = requestLength();
    }

    const size_t length = rxLength_ - offset;
    if (length == 0) {
      rxLength_ = 0;  // Echo only: keep waiting within the original timeout.
      return;
    }

    const uint8_t* frame = rx_ + offset;
    const bool measurement = length == 7 && frame[0] == 0xFE &&
                             frame[1] == activeFunction_ && frame[2] == 0x02;
    const bool exception = length == 5 && frame[0] == 0xFE &&
                           frame[1] == uint8_t(activeFunction_ | 0x80);
    // Do not scan arbitrary noise for an embedded plausible measurement.
    if (!measurement && !exception) {
      failProtocol("unexpected frame");
      return;
    }
    if (!crcValid(frame, length)) {
      ++crcErrors;
      finishError("CRC error");
      return;
    }
    if (exception) {
      const uint8_t code = frame[2];
      ++protocolErrors;
      finishError("S8 exception");
      snprintf(status_, sizeof(status_), "exception_%02X_%02X",
               unsigned(activeFunction_ | 0x80), unsigned(code));
      return;
    }

    ppm = (static_cast<uint16_t>(frame[3]) << 8) | frame[4];
    memcpy(lastFrame, frame, sizeof(lastFrame));
    lastGoodMs = now;
    ++okCount;
    valid = true;
    consecutiveFailures_ = 0;
    nextFunction_ = activeFunction_;
    inFlight_ = false;
    rxLength_ = 0;
    setStatus("ok");
  }
};
