#pragma once

#include <Arduino.h>
#include <HardwareSerial.h>
#include <string.h>

// One-shot Senseair background calibration at 400 ppm. The caller must stop
// normal sensor polling and finish its pending UART transaction before entry.
namespace S8CalibrationDetail {

struct Reply {
  bool ok = false;
  bool writeAttempted = false;
  bool hasValue = false;
  uint16_t value = 0;
  uint32_t txMs = 0;
  const char* reason = "not_started";
};

inline uint16_t crc16(const uint8_t* bytes, size_t length) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < length; ++i) {
    crc ^= bytes[i];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U)
                       : static_cast<uint16_t>(crc >> 1);
    }
  }
  return crc;
}

inline void hexByte(Print& log, uint8_t value) {
  static const char digits[] = "0123456789ABCDEF";
  log.write(static_cast<uint8_t>(digits[value >> 4]));
  log.write(static_cast<uint8_t>(digits[value & 0x0F]));
}

inline void hexWord(Print& log, uint16_t value) {
  log.print("0x");
  hexByte(log, static_cast<uint8_t>(value >> 8));
  hexByte(log, static_cast<uint8_t>(value));
}

inline void logFrame(Print& log, const char* tag, const uint8_t* bytes,
                     size_t length) {
  log.print(tag);
  if (length == 0) log.print(" -");
  for (size_t i = 0; i < length; ++i) {
    log.write(static_cast<uint8_t>(' '));
    hexByte(log, bytes[i]);
  }
  log.println();
}

inline Reply transact(HardwareSerial& uart, Print& log, uint8_t function,
                      uint16_t address, uint16_t argument,
                      const char* tracePrefix = "CAL") {
  Reply reply;
  // Keep this helper incapable of issuing any other write command.
  if ((function != 0x03 && function != 0x04 && function != 0x06) ||
      (function == 0x06 &&
       !((address == 0 && argument == 0) ||
         (address == 1 && argument == 0x7C06))) ||
      (function != 0x06 && argument != 1)) {
    reply.reason = "request_not_allowed";
    return reply;
  }

  size_t drained = 0;
  while (drained < 512 && uart.available() > 0) {
    if (uart.read() < 0) break;
    ++drained;
  }
  if (drained != 0) {
    log.print(tracePrefix);
    log.print("_DRAIN bytes=");
    log.println(static_cast<unsigned int>(drained));
  }
  if (uart.available() > 0) {
    reply.reason = "rx_drain_limit";
    return reply;
  }

  uint8_t request[8] = {
      0xFE, function, static_cast<uint8_t>(address >> 8),
      static_cast<uint8_t>(address), static_cast<uint8_t>(argument >> 8),
      static_cast<uint8_t>(argument), 0, 0};
  const uint16_t crc = crc16(request, 6);
  request[6] = static_cast<uint8_t>(crc);
  request[7] = static_cast<uint8_t>(crc >> 8);
  char traceTag[24];
  snprintf(traceTag, sizeof(traceTag), "%s_TX", tracePrefix);
  logFrame(log, traceTag, request, sizeof(request));
  reply.txMs = millis();
  reply.writeAttempted = true;
  const size_t written = uart.write(request, sizeof(request));

  uint8_t response[16]{};
  size_t length = 0;
  uint32_t lastByteMs = reply.txMs;
  bool overflow = false;
  while (static_cast<uint32_t>(millis() - reply.txMs) < 600) {
    // Storage and read work are both bounded, including a noisy input.
    size_t readBudget = sizeof(response) + 1;
    while (readBudget-- != 0 && uart.available() > 0) {
      const int value = uart.read();
      if (value < 0) break;
      if (length == sizeof(response)) {
        overflow = true;
        break;
      }
      response[length++] = static_cast<uint8_t>(value);
      lastByteMs = millis();
    }
    if (overflow) break;
    if (length != 0 && uart.available() == 0 &&
        static_cast<uint32_t>(millis() - lastByteMs) >= 8) break;
    delay(1);
  }
  snprintf(traceTag, sizeof(traceTag), "%s_RX", tracePrefix);
  logFrame(log, traceTag, response, length);

  if (written != sizeof(request)) {
    reply.reason = "tx_short_write";
    return reply;
  }
  if (overflow) {
    reply.reason = "rx_overflow";
    return reply;
  }
  if (length == 0) {
    reply.reason = "response_timeout";
    return reply;
  }
  if (length < 5) {
    reply.reason = "short_response";
    return reply;
  }
  const uint16_t receivedCrc = static_cast<uint16_t>(response[length - 2]) |
      (static_cast<uint16_t>(response[length - 1]) << 8);
  if (crc16(response, length - 2) != receivedCrc) {
    reply.reason = "response_crc";
    return reply;
  }
  if (response[0] != 0xFE) {
    reply.reason = "response_address";
    return reply;
  }
  if (length == 5 && response[1] == static_cast<uint8_t>(function | 0x80)) {
    reply.reason = "modbus_exception";
    return reply;
  }
  if (response[1] != function) {
    reply.reason = "response_function";
    return reply;
  }
  if (function == 0x06) {
    if (length != sizeof(request) ||
        memcmp(response, request, sizeof(request)) != 0) {
      reply.reason = "write_echo_mismatch";
      return reply;
    }
  } else {
    if (length != 7 || response[2] != 2) {
      reply.reason = "read_response_shape";
      return reply;
    }
    reply.value = (static_cast<uint16_t>(response[3]) << 8) | response[4];
    reply.hasValue = true;
  }
  reply.ok = true;
  reply.reason = "ok";
  return reply;
}

inline void logRead(Print& log, const char* tag, const Reply& reply) {
  log.print(tag);
  log.print(" valid=");
  log.print(reply.ok ? 1 : 0);
  log.print(" value=");
  if (reply.hasValue) hexWord(log, reply.value);
  else log.print("unknown");
  log.print(" reason=");
  log.println(reply.reason);
}

inline bool result(Print& log, bool success, bool hasHr1, uint16_t hr1,
                   bool startEcho, const char* reason) {
  log.print("CAL_RESULT success=");
  log.print(success ? 1 : 0);
  log.print(" hr1=");
  if (hasHr1) hexWord(log, hr1);
  else log.print("unknown");
  log.print(" start_echo=");
  log.print(startEcho ? 1 : 0);
  log.print(" reason=");
  log.println(reason);
  return success;
}

}  // namespace S8CalibrationDetail

inline bool runS8BackgroundCalibration(HardwareSerial& uart, Print& log) {
  using namespace S8CalibrationDetail;
  log.println("CAL_BEGIN mode=background_400ppm");

  Reply before = transact(uart, log, 0x03, 0, 1);
  logRead(log, "CAL_BEFORE_HR1", before);
  if (!before.ok) {
    return result(log, false, false, 0, false, "before_hr1_read_failed");
  }
  uint16_t lastHr1 = before.value;

  // Optional diagnostics are read-only and do not prevent calibration.
  const Reply abc = transact(uart, log, 0x03, 31, 1);
  logRead(log, "CAL_ABC_HOURS", abc);
  const Reply meterStatus = transact(uart, log, 0x04, 0, 1);
  logRead(log, "CAL_METER_STATUS", meterStatus);

  const Reply cleared = transact(uart, log, 0x06, 0, 0);
  if (!cleared.ok) {
    logRead(log, "CAL_CLEAR", cleared);
    return result(log, false, true, lastHr1, false, "clear_echo_failed");
  }
  const Reply verify = transact(uart, log, 0x03, 0, 1);
  logRead(log, "CAL_CLEARED_HR1", verify);
  if (!verify.ok) {
    return result(log, false, true, lastHr1, false, "clear_verify_failed");
  }
  lastHr1 = verify.value;
  if ((lastHr1 & 0x0020U) != 0) {
    return result(log, false, true, lastHr1, false, "ack_not_cleared");
  }

  // Exactly one start write. Never resend it, even if its echo is lost.
  const Reply start = transact(uart, log, 0x06, 1, 0x7C06);
  logRead(log, "CAL_START_ECHO", start);
  if (!start.writeAttempted) {
    return result(log, false, true, lastHr1, false, "start_not_sent");
  }

  uint32_t nextReadMs = 2100;
  bool lastAckReadOk = false;
  while (static_cast<uint32_t>(millis() - start.txMs) < 10000) {
    const uint32_t elapsed = static_cast<uint32_t>(millis() - start.txMs);
    if (elapsed < nextReadMs) {
      delay(1);
      continue;
    }
    const Reply ack = transact(uart, log, 0x03, 0, 1);
    logRead(log, "CAL_ACK_HR1", ack);
    lastAckReadOk = ack.ok;
    if (ack.ok) {
      lastHr1 = ack.value;
      if ((lastHr1 & 0x0020U) != 0) {
        return result(log, true, true, lastHr1, start.ok, "ack_confirmed");
      }
    }
    nextReadMs += 2000;
  }

  // This ten-second limit is our bounded wait, not a manufacturer promise.
  return result(log, false, true, lastHr1, start.ok,
                lastAckReadOk ? "ack_not_set_within_10s"
                              : "ack_read_failed_within_10s");
}
