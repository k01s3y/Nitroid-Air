#pragma once
#include <Arduino.h>
#include <Wire.h>

// Standalone diagnostic VL53L0X driver; no brightness or screen actions.
// Startup only: begin() is synchronous BEFORE S8/network startup, bounded by
// 2000 ms overall and 250 ms per calibration wait, plus one in-flight Wire
// register operation (Wire's existing 40 ms timeout bounds each bus phase).
// Runtime: tick() does <=1 register read OR write, max 12 read bytes. Schedule
// outside S8 pending UART work. No Wire.begin(), clock changes, or hot init retry.
// Derived init from pinned Pololu 9f3773cb48d4e4e844d689cfc529a06f96d1d264:
// https://github.com/pololu/vl53l0x-arduino/tree/9f3773cb48d4e4e844d689cfc529a06f96d1d264
// Originals + licenses: software/vendor/pololu-vl53l0x-9f3773c.
// Register status decoding follows ST's VL53L0X_get_pal_range_status in:
// https://github.com/stm32duino/VL53L0X/blob/49f877aa99664ac0c4275368235f11c4f0c3faf9/src/vl53l0x_class.cpp
// Only decoded device status 11 is accepted. This compact driver does NOT
// implement ST's additional software sigma estimator or cover-glass calibration;
// raw device status is intentionally NOT labelled ST PAL RangeStatus.
/*
Copyright (c) 2017-2022 Pololu Corporation.  For more information, see

https://www.pololu.com/
https://forum.pololu.com/

Permission is hereby granted, free of charge, to any person
obtaining a copy of this software and associated documentation
files (the "Software"), to deal in the Software without
restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

=================================================================

Most of the functionality of this library is based on the VL53L0X
API provided by ST (STSW-IMG005), and some of the explanatory
comments are quoted or paraphrased from the API source code, API
user manual (UM2039), and the VL53L0X datasheet.

The following applies to source code reproduced or derived from
the API:

-----------------------------------------------------------------

Copyright © 2016, STMicroelectronics International N.V.  All
rights reserved.

Redistribution and use in source and binary forms, with or
without modification, are permitted provided that the following
conditions are met:
* Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
* Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following
disclaimer in the documentation and/or other materials provided
with the distribution.
* Neither the name of STMicroelectronics nor the
names of its contributors may be used to endorse or promote
products derived from this software without specific prior
written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, AND
NON-INFRINGEMENT OF INTELLECTUAL PROPERTY RIGHTS ARE DISCLAIMED.
IN NO EVENT SHALL STMICROELECTRONICS INTERNATIONAL N.V. BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE
USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
DAMAGE.

-----------------------------------------------------------------
*/

namespace vl53l0x_detail {
static constexpr uint8_t Address = 0x29;
inline bool read(TwoWire& bus, uint8_t reg, uint8_t* data, uint8_t length) {
  if (!length || length > 12) return false;
  bus.beginTransmission(Address); bus.write(reg);
  if (bus.endTransmission(false) != 0) return false;
  if (bus.requestFrom(Address, size_t(length), true) != size_t(length)) return false;
  for (uint8_t i = 0; i < length; ++i) {
    if (!bus.available()) return false;
    data[i] = uint8_t(bus.read());
  }
  return true;
}
inline bool write(TwoWire& bus, uint8_t reg, const uint8_t* data, uint8_t length) {
  if (!length || length > 6) return false;
  bus.beginTransmission(Address); bus.write(reg);
  for (uint8_t i = 0; i < length; ++i) bus.write(data[i]);
  return bus.endTransmission() == 0;
}
inline bool write8(TwoWire& bus, uint8_t reg, uint8_t value) {
  return write(bus, reg, &value, 1);
}

// Boot-only subset of the Pololu initializer. Every failed transfer latches an
// error, and subsequent operations become no-ops; partial reads are never used.
class Initializer {
 public:
  explicit Initializer(TwoWire& wire) : bus_(wire), startedMs_(millis()) {}
  uint8_t modelId = 0;
  bool ioFailed = false, timedOut = false;
  bool good() { return allowed(); }
  uint8_t stopVariable() const { return stop_variable; }
  uint32_t continuousPeriod = 0;
    enum regAddr
    {
      SYSRANGE_START                              = 0x00,

      SYSTEM_THRESH_HIGH                          = 0x0C,
      SYSTEM_THRESH_LOW                           = 0x0E,

      SYSTEM_SEQUENCE_CONFIG                      = 0x01,
      SYSTEM_RANGE_CONFIG                         = 0x09,
      SYSTEM_INTERMEASUREMENT_PERIOD              = 0x04,

      SYSTEM_INTERRUPT_CONFIG_GPIO                = 0x0A,

      GPIO_HV_MUX_ACTIVE_HIGH                     = 0x84,

      SYSTEM_INTERRUPT_CLEAR                      = 0x0B,

      RESULT_INTERRUPT_STATUS                     = 0x13,
      RESULT_RANGE_STATUS                         = 0x14,

      RESULT_CORE_AMBIENT_WINDOW_EVENTS_RTN       = 0xBC,
      RESULT_CORE_RANGING_TOTAL_EVENTS_RTN        = 0xC0,
      RESULT_CORE_AMBIENT_WINDOW_EVENTS_REF       = 0xD0,
      RESULT_CORE_RANGING_TOTAL_EVENTS_REF        = 0xD4,
      RESULT_PEAK_SIGNAL_RATE_REF                 = 0xB6,

      ALGO_PART_TO_PART_RANGE_OFFSET_MM           = 0x28,

      I2C_SLAVE_DEVICE_ADDRESS                    = 0x8A,

      MSRC_CONFIG_CONTROL                         = 0x60,

      PRE_RANGE_CONFIG_MIN_SNR                    = 0x27,
      PRE_RANGE_CONFIG_VALID_PHASE_LOW            = 0x56,
      PRE_RANGE_CONFIG_VALID_PHASE_HIGH           = 0x57,
      PRE_RANGE_MIN_COUNT_RATE_RTN_LIMIT          = 0x64,

      FINAL_RANGE_CONFIG_MIN_SNR                  = 0x67,
      FINAL_RANGE_CONFIG_VALID_PHASE_LOW          = 0x47,
      FINAL_RANGE_CONFIG_VALID_PHASE_HIGH         = 0x48,
      FINAL_RANGE_CONFIG_MIN_COUNT_RATE_RTN_LIMIT = 0x44,

      PRE_RANGE_CONFIG_SIGMA_THRESH_HI            = 0x61,
      PRE_RANGE_CONFIG_SIGMA_THRESH_LO            = 0x62,

      PRE_RANGE_CONFIG_VCSEL_PERIOD               = 0x50,
      PRE_RANGE_CONFIG_TIMEOUT_MACROP_HI          = 0x51,
      PRE_RANGE_CONFIG_TIMEOUT_MACROP_LO          = 0x52,

      SYSTEM_HISTOGRAM_BIN                        = 0x81,
      HISTOGRAM_CONFIG_INITIAL_PHASE_SELECT       = 0x33,
      HISTOGRAM_CONFIG_READOUT_CTRL               = 0x55,

      FINAL_RANGE_CONFIG_VCSEL_PERIOD             = 0x70,
      FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI        = 0x71,
      FINAL_RANGE_CONFIG_TIMEOUT_MACROP_LO        = 0x72,
      CROSSTALK_COMPENSATION_PEAK_RATE_MCPS       = 0x20,

      MSRC_CONFIG_TIMEOUT_MACROP                  = 0x46,

      SOFT_RESET_GO2_SOFT_RESET_N                 = 0xBF,
      IDENTIFICATION_MODEL_ID                     = 0xC0,
      IDENTIFICATION_REVISION_ID                  = 0xC2,

      OSC_CALIBRATE_VAL                           = 0xF8,

      GLOBAL_CONFIG_VCSEL_WIDTH                   = 0x32,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_0            = 0xB0,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_1            = 0xB1,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_2            = 0xB2,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_3            = 0xB3,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_4            = 0xB4,
      GLOBAL_CONFIG_SPAD_ENABLES_REF_5            = 0xB5,

      GLOBAL_CONFIG_REF_EN_START_SELECT           = 0xB6,
      DYNAMIC_SPAD_NUM_REQUESTED_REF_SPAD         = 0x4E,
      DYNAMIC_SPAD_REF_EN_START_OFFSET            = 0x4F,
      POWER_MANAGEMENT_GO1_POWER_FORCE            = 0x80,

      VHV_CONFIG_PAD_SCL_SDA__EXTSUP_HV           = 0x89,

      ALGO_PHASECAL_LIM                           = 0x30,
      ALGO_PHASECAL_CONFIG_TIMEOUT                = 0x30,
    };

    enum vcselPeriodType { VcselPeriodPreRange, VcselPeriodFinalRange };


 private:
  TwoWire& bus_;
  uint32_t startedMs_, timeout_start_ms = 0;
  uint8_t stop_variable = 0;
  uint32_t measurement_timing_budget_us = 0;
  struct SequenceStepEnables { bool tcc, msrc, dss, pre_range, final_range; };
  struct SequenceStepTimeouts {
    uint16_t pre_range_vcsel_period_pclks, final_range_vcsel_period_pclks;
    uint16_t msrc_dss_tcc_mclks, pre_range_mclks, final_range_mclks;
    uint32_t msrc_dss_tcc_us, pre_range_us, final_range_us;
  };
  bool allowed() {
    if (uint32_t(millis() - startedMs_) >= 2000) timedOut = true;
    return !ioFailed && !timedOut;
  }
  void startTimeout() { timeout_start_ms = millis(); }
  bool checkTimeoutExpired() {
    if (uint32_t(millis() - timeout_start_ms) >= 250) timedOut = true;
    return !allowed();
  }
  uint8_t readReg(uint8_t reg) {
    uint8_t value = 0;
    if (allowed() && !read(bus_, reg, &value, 1)) ioFailed = true;
    return value;
  }
  uint16_t readReg16Bit(uint8_t reg) {
    uint8_t data[2] = {};
    if (allowed() && !read(bus_, reg, data, 2)) ioFailed = true;
    return uint16_t(uint16_t(data[0]) << 8) | data[1];
  }
  void readMulti(uint8_t reg, uint8_t* data, uint8_t length) {
    if (allowed() && !read(bus_, reg, data, length)) ioFailed = true;
  }
  void writeMulti(uint8_t reg, const uint8_t* data, uint8_t length) {
    if (allowed() && !write(bus_, reg, data, length)) ioFailed = true;
  }
  void writeReg(uint8_t reg, uint8_t value) { writeMulti(reg, &value, 1); }
  void writeReg16Bit(uint8_t reg, uint16_t value) {
    const uint8_t data[] = {uint8_t(value >> 8), uint8_t(value)};
    writeMulti(reg, data, 2);
  }
  void writeReg32Bit(uint8_t reg, uint32_t value) {
    const uint8_t data[] = {uint8_t(value >> 24), uint8_t(value >> 16),
                          uint8_t(value >> 8), uint8_t(value)};
    writeMulti(reg, data, 4);
  }
  static uint8_t decodeVcselPeriod(uint8_t value) { return uint8_t((value + 1) << 1); }
  static uint32_t calcMacroPeriod(uint8_t period) {
    return ((uint32_t(2304) * period * 1655) + 500) / 1000;
  }
 public:
  bool init(bool io_2v8)
  {
    modelId = readReg(IDENTIFICATION_MODEL_ID);
    if (modelId != 0xEE) { return false; }
    if (io_2v8)
    {
      writeReg(VHV_CONFIG_PAD_SCL_SDA__EXTSUP_HV,
        readReg(VHV_CONFIG_PAD_SCL_SDA__EXTSUP_HV) | 0x01); 
    }
    writeReg(0x88, 0x00);
    writeReg(0x80, 0x01);
    writeReg(0xFF, 0x01);
    writeReg(0x00, 0x00);
    stop_variable = readReg(0x91);
    writeReg(0x00, 0x01);
    writeReg(0xFF, 0x00);
    writeReg(0x80, 0x00);
    writeReg(MSRC_CONFIG_CONTROL, readReg(MSRC_CONFIG_CONTROL) | 0x12);
    setSignalRateLimit(0.25);
    writeReg(SYSTEM_SEQUENCE_CONFIG, 0xFF);
    uint8_t spad_count;
    bool spad_type_is_aperture;
    if (!getSpadInfo(&spad_count, &spad_type_is_aperture)) { return false; }
    uint8_t ref_spad_map[6] = {};
    readMulti(GLOBAL_CONFIG_SPAD_ENABLES_REF_0, ref_spad_map, 6);
    writeReg(0xFF, 0x01);
    writeReg(DYNAMIC_SPAD_REF_EN_START_OFFSET, 0x00);
    writeReg(DYNAMIC_SPAD_NUM_REQUESTED_REF_SPAD, 0x2C);
    writeReg(0xFF, 0x00);
    writeReg(GLOBAL_CONFIG_REF_EN_START_SELECT, 0xB4);
    uint8_t first_spad_to_enable = spad_type_is_aperture ? 12 : 0; 
    uint8_t spads_enabled = 0;
    for (uint8_t i = 0; i < 48; i++)
    {
      if (i < first_spad_to_enable || spads_enabled == spad_count)
      {
        ref_spad_map[i / 8] &= ~(1 << (i % 8));
      }
      else if ((ref_spad_map[i / 8] >> (i % 8)) & 0x1)
      {
        spads_enabled++;
      }
    }
    writeMulti(GLOBAL_CONFIG_SPAD_ENABLES_REF_0, ref_spad_map, 6);
    writeReg(0xFF, 0x01);
    writeReg(0x00, 0x00);
    writeReg(0xFF, 0x00);
    writeReg(0x09, 0x00);
    writeReg(0x10, 0x00);
    writeReg(0x11, 0x00);
    writeReg(0x24, 0x01);
    writeReg(0x25, 0xFF);
    writeReg(0x75, 0x00);
    writeReg(0xFF, 0x01);
    writeReg(0x4E, 0x2C);
    writeReg(0x48, 0x00);
    writeReg(0x30, 0x20);
    writeReg(0xFF, 0x00);
    writeReg(0x30, 0x09);
    writeReg(0x54, 0x00);
    writeReg(0x31, 0x04);
    writeReg(0x32, 0x03);
    writeReg(0x40, 0x83);
    writeReg(0x46, 0x25);
    writeReg(0x60, 0x00);
    writeReg(0x27, 0x00);
    writeReg(0x50, 0x06);
    writeReg(0x51, 0x00);
    writeReg(0x52, 0x96);
    writeReg(0x56, 0x08);
    writeReg(0x57, 0x30);
    writeReg(0x61, 0x00);
    writeReg(0x62, 0x00);
    writeReg(0x64, 0x00);
    writeReg(0x65, 0x00);
    writeReg(0x66, 0xA0);
    writeReg(0xFF, 0x01);
    writeReg(0x22, 0x32);
    writeReg(0x47, 0x14);
    writeReg(0x49, 0xFF);
    writeReg(0x4A, 0x00);
    writeReg(0xFF, 0x00);
    writeReg(0x7A, 0x0A);
    writeReg(0x7B, 0x00);
    writeReg(0x78, 0x21);
    writeReg(0xFF, 0x01);
    writeReg(0x23, 0x34);
    writeReg(0x42, 0x00);
    writeReg(0x44, 0xFF);
    writeReg(0x45, 0x26);
    writeReg(0x46, 0x05);
    writeReg(0x40, 0x40);
    writeReg(0x0E, 0x06);
    writeReg(0x20, 0x1A);
    writeReg(0x43, 0x40);
    writeReg(0xFF, 0x00);
    writeReg(0x34, 0x03);
    writeReg(0x35, 0x44);
    writeReg(0xFF, 0x01);
    writeReg(0x31, 0x04);
    writeReg(0x4B, 0x09);
    writeReg(0x4C, 0x05);
    writeReg(0x4D, 0x04);
    writeReg(0xFF, 0x00);
    writeReg(0x44, 0x00);
    writeReg(0x45, 0x20);
    writeReg(0x47, 0x08);
    writeReg(0x48, 0x28);
    writeReg(0x67, 0x00);
    writeReg(0x70, 0x04);
    writeReg(0x71, 0x01);
    writeReg(0x72, 0xFE);
    writeReg(0x76, 0x00);
    writeReg(0x77, 0x00);
    writeReg(0xFF, 0x01);
    writeReg(0x0D, 0x01);
    writeReg(0xFF, 0x00);
    writeReg(0x80, 0x01);
    writeReg(0x01, 0xF8);
    writeReg(0xFF, 0x01);
    writeReg(0x8E, 0x01);
    writeReg(0x00, 0x01);
    writeReg(0xFF, 0x00);
    writeReg(0x80, 0x00);
    writeReg(SYSTEM_INTERRUPT_CONFIG_GPIO, 0x04);
    writeReg(GPIO_HV_MUX_ACTIVE_HIGH, readReg(GPIO_HV_MUX_ACTIVE_HIGH) & ~0x10); 
    writeReg(SYSTEM_INTERRUPT_CLEAR, 0x01);
    measurement_timing_budget_us = getMeasurementTimingBudget();
    writeReg(SYSTEM_SEQUENCE_CONFIG, 0xE8);
    setMeasurementTimingBudget(measurement_timing_budget_us);
    writeReg(SYSTEM_SEQUENCE_CONFIG, 0x01);
    if (!performSingleRefCalibration(0x40)) { return false; }
    writeReg(SYSTEM_SEQUENCE_CONFIG, 0x02);
    if (!performSingleRefCalibration(0x00)) { return false; }
    writeReg(SYSTEM_SEQUENCE_CONFIG, 0xE8);
    return true;
  }

  bool setSignalRateLimit(float limit_Mcps)
  {
    if (limit_Mcps < 0 || limit_Mcps > 511.99) { return false; }
    writeReg16Bit(FINAL_RANGE_CONFIG_MIN_COUNT_RATE_RTN_LIMIT, uint16_t(limit_Mcps * (1 << 7)));
    return true;
  }

  bool setMeasurementTimingBudget(uint32_t budget_us)
  {
    SequenceStepEnables enables;
    SequenceStepTimeouts timeouts;
    uint16_t const StartOverhead     = 1910;
    uint16_t const EndOverhead        = 960;
    uint16_t const MsrcOverhead       = 660;
    uint16_t const TccOverhead        = 590;
    uint16_t const DssOverhead        = 690;
    uint16_t const PreRangeOverhead   = 660;
    uint16_t const FinalRangeOverhead = 550;
    uint32_t used_budget_us = StartOverhead + EndOverhead;
    getSequenceStepEnables(&enables);
    getSequenceStepTimeouts(&enables, &timeouts);
    if (enables.tcc)
    {
      used_budget_us += (timeouts.msrc_dss_tcc_us + TccOverhead);
    }
    if (enables.dss)
    {
      used_budget_us += 2 * (timeouts.msrc_dss_tcc_us + DssOverhead);
    }
    else if (enables.msrc)
    {
      used_budget_us += (timeouts.msrc_dss_tcc_us + MsrcOverhead);
    }
    if (enables.pre_range)
    {
      used_budget_us += (timeouts.pre_range_us + PreRangeOverhead);
    }
    if (enables.final_range)
    {
      used_budget_us += FinalRangeOverhead;
      if (used_budget_us > budget_us)
      {
        return false;
      }
      uint32_t final_range_timeout_us = budget_us - used_budget_us;
      uint32_t final_range_timeout_mclks =
        timeoutMicrosecondsToMclks(final_range_timeout_us,
                                   uint8_t(timeouts.final_range_vcsel_period_pclks));
      if (enables.pre_range)
      {
        final_range_timeout_mclks += timeouts.pre_range_mclks;
      }
      writeReg16Bit(FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI,
        encodeTimeout(final_range_timeout_mclks));
      measurement_timing_budget_us = budget_us; 
    }
    return true;
  }

  uint32_t getMeasurementTimingBudget()
  {
    SequenceStepEnables enables;
    SequenceStepTimeouts timeouts;
    uint16_t const StartOverhead     = 1910;
    uint16_t const EndOverhead        = 960;
    uint16_t const MsrcOverhead       = 660;
    uint16_t const TccOverhead        = 590;
    uint16_t const DssOverhead        = 690;
    uint16_t const PreRangeOverhead   = 660;
    uint16_t const FinalRangeOverhead = 550;
    uint32_t budget_us = StartOverhead + EndOverhead;
    getSequenceStepEnables(&enables);
    getSequenceStepTimeouts(&enables, &timeouts);
    if (enables.tcc)
    {
      budget_us += (timeouts.msrc_dss_tcc_us + TccOverhead);
    }
    if (enables.dss)
    {
      budget_us += 2 * (timeouts.msrc_dss_tcc_us + DssOverhead);
    }
    else if (enables.msrc)
    {
      budget_us += (timeouts.msrc_dss_tcc_us + MsrcOverhead);
    }
    if (enables.pre_range)
    {
      budget_us += (timeouts.pre_range_us + PreRangeOverhead);
    }
    if (enables.final_range)
    {
      budget_us += (timeouts.final_range_us + FinalRangeOverhead);
    }
    measurement_timing_budget_us = budget_us; 
    return budget_us;
  }

  uint8_t getVcselPulsePeriod(vcselPeriodType type)
  {
    if (type == VcselPeriodPreRange)
    {
      return decodeVcselPeriod(readReg(PRE_RANGE_CONFIG_VCSEL_PERIOD));
    }
    else if (type == VcselPeriodFinalRange)
    {
      return decodeVcselPeriod(readReg(FINAL_RANGE_CONFIG_VCSEL_PERIOD));
    }
    else { return 255; }
  }

  void startContinuous(uint32_t period_ms)
  {
    writeReg(0x80, 0x01);
    writeReg(0xFF, 0x01);
    writeReg(0x00, 0x00);
    writeReg(0x91, stop_variable);
    writeReg(0x00, 0x01);
    writeReg(0xFF, 0x00);
    writeReg(0x80, 0x00);
    if (period_ms != 0)
    {
      uint16_t osc_calibrate_val = readReg16Bit(OSC_CALIBRATE_VAL);
      if (osc_calibrate_val != 0)
      {
        period_ms *= osc_calibrate_val;
      }
      continuousPeriod = period_ms;
      writeReg32Bit(SYSTEM_INTERMEASUREMENT_PERIOD, period_ms);
      writeReg(SYSRANGE_START, 0x04); 
    }
    else
    {
      writeReg(SYSRANGE_START, 0x02); 
    }
  }

  bool getSpadInfo(uint8_t * count, bool * type_is_aperture)
  {
    uint8_t tmp;
    writeReg(0x80, 0x01);
    writeReg(0xFF, 0x01);
    writeReg(0x00, 0x00);
    writeReg(0xFF, 0x06);
    writeReg(0x83, readReg(0x83) | 0x04);
    writeReg(0xFF, 0x07);
    writeReg(0x81, 0x01);
    writeReg(0x80, 0x01);
    writeReg(0x94, 0x6b);
    writeReg(0x83, 0x00);
    startTimeout();
    while (readReg(0x83) == 0x00)
    {
      if (checkTimeoutExpired()) { return false; }
    }
    writeReg(0x83, 0x01);
    tmp = readReg(0x92);
    *count = tmp & 0x7f;
    *type_is_aperture = (tmp >> 7) & 0x01;
    writeReg(0x81, 0x00);
    writeReg(0xFF, 0x06);
    writeReg(0x83, readReg(0x83)  & ~0x04);
    writeReg(0xFF, 0x01);
    writeReg(0x00, 0x01);
    writeReg(0xFF, 0x00);
    writeReg(0x80, 0x00);
    return true;
  }

  void getSequenceStepEnables(SequenceStepEnables * enables)
  {
    uint8_t sequence_config = readReg(SYSTEM_SEQUENCE_CONFIG);
    enables->tcc          = (sequence_config >> 4) & 0x1;
    enables->dss          = (sequence_config >> 3) & 0x1;
    enables->msrc         = (sequence_config >> 2) & 0x1;
    enables->pre_range    = (sequence_config >> 6) & 0x1;
    enables->final_range  = (sequence_config >> 7) & 0x1;
  }

  void getSequenceStepTimeouts(SequenceStepEnables const * enables, SequenceStepTimeouts * timeouts)
  {
    timeouts->pre_range_vcsel_period_pclks = getVcselPulsePeriod(VcselPeriodPreRange);
    timeouts->msrc_dss_tcc_mclks = readReg(MSRC_CONFIG_TIMEOUT_MACROP) + 1;
    timeouts->msrc_dss_tcc_us =
      timeoutMclksToMicroseconds(timeouts->msrc_dss_tcc_mclks,
                                 uint8_t(timeouts->pre_range_vcsel_period_pclks));
    timeouts->pre_range_mclks =
      decodeTimeout(readReg16Bit(PRE_RANGE_CONFIG_TIMEOUT_MACROP_HI));
    timeouts->pre_range_us =
      timeoutMclksToMicroseconds(timeouts->pre_range_mclks,
                                 uint8_t(timeouts->pre_range_vcsel_period_pclks));
    timeouts->final_range_vcsel_period_pclks = getVcselPulsePeriod(VcselPeriodFinalRange);
    timeouts->final_range_mclks =
      decodeTimeout(readReg16Bit(FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI));
    if (enables->pre_range)
    {
      timeouts->final_range_mclks -= timeouts->pre_range_mclks;
    }
    timeouts->final_range_us =
      timeoutMclksToMicroseconds(timeouts->final_range_mclks,
                                 uint8_t(timeouts->final_range_vcsel_period_pclks));
  }

  uint16_t decodeTimeout(uint16_t reg_val)
  {
    if ((reg_val >> 8) > 15) return 0;
    return (uint16_t)((reg_val & 0x00FF) <<
           (uint16_t)((reg_val & 0xFF00) >> 8)) + 1;
  }

  uint16_t encodeTimeout(uint32_t timeout_mclks)
  {
    uint32_t ls_byte = 0;
    uint16_t ms_byte = 0;
    if (timeout_mclks > 0)
    {
      ls_byte = timeout_mclks - 1;
      while ((ls_byte & 0xFFFFFF00) > 0)
      {
        ls_byte >>= 1;
        ms_byte++;
      }
      return (ms_byte << 8) | (ls_byte & 0xFF);
    }
    else { return 0; }
  }

  uint32_t timeoutMclksToMicroseconds(uint16_t timeout_period_mclks, uint8_t vcsel_period_pclks)
  {
    uint32_t macro_period_ns = calcMacroPeriod(vcsel_period_pclks);
    if (!macro_period_ns) return 0;
    return ((timeout_period_mclks * macro_period_ns) + 500) / 1000;
  }

  uint32_t timeoutMicrosecondsToMclks(uint32_t timeout_period_us, uint8_t vcsel_period_pclks)
  {
    uint32_t macro_period_ns = calcMacroPeriod(vcsel_period_pclks);
    if (!macro_period_ns) return 0;
    return (((timeout_period_us * 1000) + (macro_period_ns / 2)) / macro_period_ns);
  }

  bool performSingleRefCalibration(uint8_t vhv_init_byte)
  {
    writeReg(SYSRANGE_START, 0x01 | vhv_init_byte); 
    startTimeout();
    while ((readReg(RESULT_INTERRUPT_STATUS) & 0x07) == 0)
    {
      if (checkTimeoutExpired()) { return false; }
    }
    writeReg(SYSTEM_INTERRUPT_CLEAR, 0x01);
    writeReg(SYSRANGE_START, 0x00);
    return true;
  }
};
}  // namespace vl53l0x_detail

class Vl53l0xSensor {
 public:
  bool present = false, ready = false, valid = false;
  uint8_t modelId = 0, rawStatusRegister = 0, rawRangeStatus = 0xff;
  uint16_t distanceMm = 0, rawDistanceMm = 0;
  uint16_t signalRateRaw = 0, ambientRateRaw = 0;  // Q9.7 MCPS.
  uint32_t lastGoodMs = 0, lastSampleMs = 0;
  uint32_t okCount = 0, invalidCount = 0, sampleCount = 0;
  uint32_t ioErrors = 0, timeoutCount = 0, droppedCount = 0;

  // Call once during startup, after Wire configuration, before S8/network init.
  // Never call from the normal scheduler; recovery from a bus fault needs reboot.
  bool begin(TwoWire& bus, uint32_t now) {
    (void)now;
    *this = Vl53l0xSensor();
    bus_ = &bus;
    vl53l0x_detail::Initializer init(bus);
    const bool initialized = init.init(true);
    modelId = init.modelId;
    present = modelId == 0xee;
    if (initialized && init.good()) init.startContinuous(100);
    if (!initialized || !init.good()) {
      if (init.ioFailed) { ++ioErrors; status_ = "I2C init error"; }
      else if (init.timedOut) { ++timeoutCount; status_ = "init timeout"; }
      else status_ = "unsupported ID";
      return false;
    }
    stopVariable_ = init.stopVariable();
    period_ = init.continuousPeriod;
    ready = active_ = true;
    state_ = State::Poll;
    lastTickMs_ = lastFrameMs_ = millis();
    lastPollMs_ = lastTickMs_ - 25;
    status_ = "waiting";
    return true;
  }
  const char* status() const { return status_; }
  bool enabled() const { return enabled_; }
  // Last confirmed continuous start/stop. On an I2C fault ready=false and this
  // flag is not proof of physical standby; report the error, not "off".
  bool active() const { return active_; }
  // Main-loop only. No bus work here; finish a banked transition before following
  // a changed request so rapid toggles cannot strand the sensor on another page.
  void setEnabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    invalidateCache();
    if (!ready) return;
    if (state_ == State::Starting || state_ == State::Stopping) return;
    transitionStep_ = 0;
    state_ = enabled ? State::Starting : State::Stopping;
    status_ = enabled ? "starting" : "stopping";
  }
  bool fresh(uint32_t now) const {
    return ready && enabled_ && active_ && valid && uint32_t(now - lastGoodMs) < 1500;
  }
  void tick(uint32_t now) {
    if (!ready || !bus_) return;
    if (state_ == State::Starting || state_ == State::Stopping) {
      transitionTick(); return;
    }
    if (state_ == State::Standby) return;
    // A result can remain latched across a long scheduler pause. Discard it
    // before polling again instead of giving an old hand position a fresh time.
    if (uint32_t(now - lastTickMs_) >= 1500) {
      valid = false; pending_ = false; ++droppedCount;
      state_ = State::Clear;
      status_ = "stale";
    }
    lastTickMs_ = now;
    if (valid && uint32_t(now - lastGoodMs) >= 1500) valid = false;
    switch (state_) {
      case State::Poll: {
        if (uint32_t(now - lastPollMs_) < 25) return;
        uint8_t irq = 0;
        if (!vl53l0x_detail::read(*bus_, 0x13, &irq, 1)) { fail(); return; }
        lastPollMs_ = millis();
        if ((irq & 7) != 0) {
          pending_ = false;
          state_ = State::Read;
        } else if (uint32_t(lastPollMs_ - lastFrameMs_) >= 1000) {
          valid = false;
          if (!rangeTimedOut_) { ++timeoutCount; rangeTimedOut_ = true; }
          status_ = "range timeout";
        }
        return;
      }
      case State::Read: {
        uint8_t data[12];
        if (!vl53l0x_detail::read(*bus_, 0x14, data, 12)) { fail(); return; }
        pendingStatus_ = data[0];
        pendingDistance_ = uint16_t(uint16_t(data[10]) << 8) | data[11];
        pendingSignal_ = uint16_t(uint16_t(data[6]) << 8) | data[7];
        pendingAmbient_ = uint16_t(uint16_t(data[8]) << 8) | data[9];
        pendingMs_ = millis();
        pending_ = true;
        state_ = State::Clear;
        return;
      }
      case State::Clear:
        if (!vl53l0x_detail::write8(*bus_, 0x0b, 1)) { fail(); return; }
        lastFrameMs_ = millis();
        lastPollMs_ = lastFrameMs_;
        rangeTimedOut_ = false;
        if (pending_ && discardNext_) {
          // A completed measurement may have survived stop/restart. Only a
          // subsequent frame can establish a fresh position after resuming.
          discardNext_ = false; valid = false; ++droppedCount;
          status_ = "waiting";
        } else if (pending_ && uint32_t(lastFrameMs_ - pendingMs_) < 250) {
          rawStatusRegister = pendingStatus_;
          rawRangeStatus = uint8_t((pendingStatus_ & 0x78) >> 3);
          rawDistanceMm = pendingDistance_;
          signalRateRaw = pendingSignal_; ambientRateRaw = pendingAmbient_;
          lastSampleMs = pendingMs_;
          ++sampleCount;
          // Status 11 is device RANGE_COMPLETE; reject zero/sentinels and
          // readings beyond the specified nominal 2 m range during this test.
          valid = rawRangeStatus == 11 && rawDistanceMm > 0 && rawDistanceMm <= 2000;
          if (valid) {
            distanceMm = rawDistanceMm; lastGoodMs = pendingMs_; ++okCount;
            status_ = "ready";
          } else {
            ++invalidCount;
            status_ = rawRangeStatus == 11 ? "out of range" : "invalid range";
          }
        } else {
          valid = false;
          if (pending_) ++droppedCount;
          status_ = "waiting";
        }
        pending_ = false;
        state_ = State::Poll;
        return;
      case State::Stopped: case State::Standby:
      case State::Starting: case State::Stopping: return;
    }
  }
 private:
  enum class State : uint8_t { Stopped, Poll, Read, Clear, Standby, Starting, Stopping };
  TwoWire* bus_ = nullptr;
  State state_ = State::Stopped;
  const char* status_ = "not started";
  uint32_t lastPollMs_ = 0, lastTickMs_ = 0, lastFrameMs_ = 0, pendingMs_ = 0;
  bool pending_ = false, rangeTimedOut_ = false;
  bool enabled_ = true, active_ = false, discardNext_ = false;
  uint8_t stopVariable_ = 0, transitionStep_ = 0;
  uint32_t period_ = 0;
  uint8_t pendingStatus_ = 0;
  uint16_t pendingDistance_ = 0, pendingSignal_ = 0, pendingAmbient_ = 0;
  void invalidateCache() {
    valid = pending_ = false;
    distanceMm = rawDistanceMm = signalRateRaw = ambientRateRaw = 0;
    rawStatusRegister = 0; rawRangeStatus = 0xff;
    lastGoodMs = lastSampleMs = 0;
  }
  void transitionTick() {
    // Pinned Pololu stopContinuous/startContinuous writes, one register per
    // tick. Calibration/stop-variable were captured once during startup.
    static const uint8_t stop[][2] = {
      {0x00,1},{0xff,1},{0x00,0},{0x91,0},{0x00,1},{0xff,0},{0x0b,1}
    };
    static const uint8_t start[][2] = {
      {0x80,1},{0xff,1},{0x00,0},{0x91,0},{0x00,1},{0xff,0},{0x80,0},{0x0b,1}
    };
    const bool starting = state_ == State::Starting;
    bool ok;
    if (starting && transitionStep_ == 8) {
      const uint8_t data[] = {uint8_t(period_ >> 24),uint8_t(period_ >> 16),
                             uint8_t(period_ >> 8),uint8_t(period_)};
      ok = vl53l0x_detail::write(*bus_,0x04,data,4);
    } else if (starting && transitionStep_ == 9) {
      ok = vl53l0x_detail::write8(*bus_,0x00,4);
    } else {
      const uint8_t* pair = starting ? start[transitionStep_] : stop[transitionStep_];
      const uint8_t value = starting && transitionStep_ == 3 ? stopVariable_ : pair[1];
      ok = vl53l0x_detail::write8(*bus_,pair[0],value);
    }
    if (!ok) { fail(); return; }
    if (++transitionStep_ < (starting ? 10 : 7)) return;
    active_ = starting;
    transitionStep_ = 0;
    lastTickMs_ = lastFrameMs_ = millis();
    lastPollMs_ = lastTickMs_;
    rangeTimedOut_ = false;
    if (starting) discardNext_ = true;
    if (enabled_ != active_) {
      state_ = enabled_ ? State::Starting : State::Stopping;
      status_ = enabled_ ? "starting" : "stopping";
    } else {
      state_ = active_ ? State::Poll : State::Standby;
      status_ = active_ ? "waiting" : "standby";
    }
  }
  void fail() {
    ++ioErrors; ready = valid = false; pending_ = false;
    status_ = "I2C error - restart"; state_ = State::Stopped;
  }
};
