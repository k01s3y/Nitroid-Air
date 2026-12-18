#include <Arduino.h>
#include <Wire.h>
#ifndef HT501_USE_TFT
#define HT501_USE_TFT 1
#endif
#if HT501_USE_TFT
#include "TftDisplay.h"
#else
#include <U8g2lib.h>
#endif
#include <driver/gpio.h>
#include "S8Sensor.h"
#include "Sht30Sensor.h"
#include "Bmp280Sensor.h"
#include "OpticalSensors.h"
#include "Vl53l0xSensor.h"
#include "Sgp41Sensor.h"
#include "BoardLight.h"
#include "DisplayControl.h"
#include "DistanceControl.h"
#include "S8Calibration.h"
#include "MonitorService.h"
#if NITROID_OTA
// Override the Arduino core's weak default so startup can test its own services.
extern "C" bool verifyRollbackLater() { return true; }
#endif

// Standalone sensors: electrically disconnected from the original HT-501 PCB.
// S8 RX <- GPIO10 (ESP TX); S8 TX -> GPIO1 (ESP RX).
// SHT30 and BMP280 share SDA=6/SCL=7. OLED uses software I2C on SDA=4/SCL=5.
// BMP280: VCC/CSB=3V3, GND/SDO=GND (I2C address0x76).
constexpr int S8_RX_PIN = 1;
constexpr int S8_TX_PIN = 10;
constexpr int SHT_SDA_PIN = 6;
constexpr int SHT_SCL_PIN = 7;
constexpr uint32_t SHT_BUS_HZ = 10000;

#if HT501_USE_TFT
TftDisplay display;
#else
U8G2_SSD1306_128X64_NONAME_F_SW_I2C display(U8G2_R0, 5, 4, U8X8_PIN_NONE);
#endif
S8Sensor s8(Serial1);
Sht30Sensor sht;
Bmp280Sensor bmp;
Veml7700Sensor light;
Vl53l0xSensor rangeSensor;
Sgp41Sensor gasSensor;
BoardLight boardLight;
bool lightTurn = true;
DisplayControl displayControl;
DistanceControl distanceControl;
monitor::MonitorService monitorService;
uint32_t lastPublishMs = 0;
uint32_t lastLightRulesMs = 0;
bool screenOn = true;
uint8_t screenBrightness = 38;
bool shtBusReady = false;
uint32_t lastScreenMs = 0, lastLogMs = 0;
uint32_t loggedS8Count = 0, loggedShtCount = 0;
uint32_t loggedBmpCount = 0;
uint32_t loggedS8Request = 0, loggedRxCapture = 0;
bool displayFramePending = false;
uint8_t displayNextRow = 0;
uint32_t maxDisplaySliceMs = 0, maxLoopGapMs = 0, previousLoopMs = 0;
bool calibrationRequested = false, calibrationAttempted = false;
bool diagnosticsRequested = true;
bool s8MeterStatusKnown = false;
uint16_t s8MeterStatus = 0;
uint32_t lastS8DiagnosticMs = 0;
#if HT501_USE_TFT && HT501_TFT_35 && HT501_TFT_COLOR_TEST
int8_t requestedPaletteAction = -1, requestedPalettePage = -1, requestedPaletteMode = -1;
bool paletteCycle = false;
uint32_t lastPalettePageMs = 0;
#endif

void readConsole() {
  // USB-only setup; credentials are neither echoed nor compiled into firmware.
  static char command[192];
  static size_t used = 0;
  static bool overflow = false;
  while (Serial0.available()) {
    const char c = char(Serial0.read());
    if (c == '\r') continue;
    if (c == '\n') {
      command[used] = '\0';
      if (!overflow && strcmp(command, "INFO") == 0) {
#if HT501_USE_TFT && HT501_TFT_35
        const char *screen = "ST7796";
#elif HT501_USE_TFT
        const char *screen = "ST7789";
#else
        const char *screen = "SSD1306";
#endif
#if HT501_USE_TFT
        const int backlight = TFT_BL_PIN;
#else
        const int backlight = -1;
#endif
        Serial0.printf("INFO project=HT501_Standalone firmware=tft35-ota chip=ESP32-C3 display=%s backlight_pin=%d\r\n", screen, backlight);
#if NITROID_OTA
        Serial0.printf("OTA running=%s\r\n",esp_ota_get_running_partition()->label);
#endif
      } else if (!overflow && strcmp(command, "BCAL400") == 0) {
        if (calibrationAttempted || calibrationRequested) {
          Serial0.println("CAL_REJECT already_requested_this_boot");
        } else {
          calibrationRequested = true;
          Serial0.println("CAL_QUEUED target=400ppm");
        }
      } else if (!overflow && strcmp(command, "S8DIAG") == 0) {
        diagnosticsRequested = true;
        Serial0.println("DIAG_QUEUED read_only=1");
      } else if (!overflow && strcmp(command, "WIFISETUP") == 0) {
        monitorService.requestSetup();
        Serial0.println("WIFI_SETUP_REQUESTED");
#if HT501_USE_TFT && HT501_TFT_35 && HT501_TFT_COLOR_TEST
      } else if (!overflow && strcmp(command, "TFTTEST 0") == 0) {
        requestedPaletteAction = 0;
        Serial0.println("TFT_TEST_QUEUED off");
      } else if (!overflow && strcmp(command, "TFTTEST 1") == 0) {
        requestedPaletteAction = 1;
        Serial0.println("TFT_TEST_QUEUED overview");
      } else if (!overflow && strcmp(command, "TFTCYCLE 1") == 0) {
        requestedPaletteAction = 2;
        Serial0.println("TFT_TEST_QUEUED cycle_3s");
      } else if (!overflow && strcmp(command, "TFTCYCLE 0") == 0) {
        requestedPaletteAction = 3;
        Serial0.println("TFT_TEST_QUEUED pause");
      } else if (!overflow && strlen(command) == 9 && strncmp(command, "TFTPAGE ", 8) == 0 && command[8] >= '0' && command[8] <= '7') {
        requestedPalettePage = command[8] - '0';
        Serial0.println("TFT_PAGE_QUEUED");
      } else if (!overflow && strlen(command) == 9 && strncmp(command, "TFTMODE ", 8) == 0 && command[8] >= '0' && command[8] <= '3') {
        requestedPaletteMode = command[8] - '0';
        Serial0.println("TFT_MODE_QUEUED");
#endif
      } else if (!overflow && strncmp(command, "WIFI ", 5) == 0) {
        char *separator = strchr(command + 5, '\t');
        bool accepted = false;
        if (separator) {
          *separator = '\0';
          accepted = monitorService.configureWifi(command + 5, separator + 1);
        }
        Serial0.println(accepted ? "WIFI_CONFIG_QUEUED" : "WIFI_CONFIG_REJECTED");
      }
      memset(command, 0, sizeof(command));
      used = 0;
      overflow = false;
    } else if (used + 1 < sizeof(command)) {
      command[used++] = c;
    } else {
      overflow = true;
    }
  }
}

void performS8Diagnostics() {
  // Called only after the normal CO2 request has finished. FC04 reads only;
  // never write the status, acknowledgement, calibration or ABC registers.
  using namespace S8CalibrationDetail;
  diagnosticsRequested = false;
  Serial0.println("DIAG_BEGIN read_only=1");
  delay(10);
  const Reply meter = transact(Serial1, Serial0, 0x04, 0, 1, "DIAG");
  s8MeterStatusKnown = meter.ok;
  if (meter.ok) s8MeterStatus = meter.value;
  logRead(Serial0, "DIAG_METER_STATUS", meter);
  delay(10);
  const Reply co2 = transact(Serial1, Serial0, 0x04, 3, 1, "DIAG");
  logRead(Serial0, "DIAG_CO2_IR4", co2);
  if (co2.ok) Serial0.printf("DIAG_CO2_RAW_U16 value=%u\r\n", unsigned(co2.value));
  lastS8DiagnosticMs = millis();
  Serial0.println("DIAG_END");
}

#if HT501_USE_TFT
void updateDisplayLanguage() {
  const auto language = monitorService.displayState().language;
  display.setEnglish(language == ui_language::Choice::English,
                     language != ui_language::Choice::Unset);
}
#endif

void performRequestedCalibration() {
  calibrationRequested = false;
  calibrationAttempted = true;
  displayFramePending = false;
#if HT501_USE_TFT
  updateDisplayLanguage();
  display.showCalibration();
  // No UART request is active here; finish the status picture before bCAL.
  while (display.pending()) { display.serviceOneStrip(); delay(1); }
#else
  display.clearBuffer();
  display.setFont(u8g2_font_6x12_t_cyrillic);
  const bool english=monitorService.displayState().language==ui_language::Choice::English;
  display.drawUTF8(0, 18, english ? "S8 calibration" : "Калибровка S8");
  display.drawStr(0, 36, "bCAL / 400 ppm");
  display.drawUTF8(0, 54, english ? "Fresh air" : "Свежий воздух");
  // No S8 request is pending here. Sending this complete status screen
  // before the calibration transactions cannot delay their reception.
  display.sendBuffer();
#endif
  runS8BackgroundCalibration(Serial1, Serial0);
  s8MeterStatusKnown = false;
  diagnosticsRequested = true;
  s8.begin();
  loggedS8Count = loggedS8Request = loggedRxCapture = 0;
  previousLoopMs = 0;
  lastScreenMs = millis();
  drawScreen(lastScreenMs);
}

void drawScreen(uint32_t now) {
  if (!screenOn) return;
#if HT501_USE_TFT
  updateDisplayLanguage();
  TftSnapshot snapshot{};
  const bool statusFresh = s8MeterStatusKnown && now - lastS8DiagnosticMs <= 35000;
  snapshot.co2Raw = s8.ppm;
  snapshot.co2Error = s8MeterStatus;
  snapshot.co2Fresh = s8.fresh(now);
  snapshot.co2StatusKnown = statusFresh;
  snapshot.co2Usable = statusFresh && s8MeterStatus == 0 && snapshot.co2Fresh && s8.ppm <= 10000;
  snapshot.temperatureC = sht.temperatureC;
  snapshot.humidityRH = sht.humidityRH;
  snapshot.climateValid = sht.fresh(now);
  snapshot.pressureValid = bmp.fresh(now);
  const auto settings = monitorService.displayState();
  snapshot.pressurePa = pressure_reference::displayedPa(bmp.pressurePa, settings.pressure);
  snapshot.pressureSeaLevel = settings.pressure.seaLevel;
  snapshot.pressureMmhg = settings.pressureMmhg;
  snapshot.pressureTrendValid = monitorService.pressureTrend3h(snapshot.pressureDelta3hHpa);
  snapshot.illuminanceLux = light.lux;
  snapshot.illuminanceValid = light.fresh(now);
  snapshot.gasPresent = gasSensor.present;
  snapshot.gasReady = gasSensor.ready;
  snapshot.gasFresh = gasSensor.fresh(now);
  snapshot.gasWarming = strcmp(gasSensor.status(), "starting") == 0 ||
      strcmp(gasSensor.status(), "conditioning") == 0 || strcmp(gasSensor.status(), "warmup") == 0;
  snapshot.vocValid = gasSensor.vocValid && snapshot.gasFresh;
  snapshot.noxValid = gasSensor.noxValid && snapshot.gasFresh;
  snapshot.vocIndex = gasSensor.vocIndex;
  snapshot.noxIndex = gasSensor.noxIndex;
  snapshot.distanceProbe = settings.distanceMode == 2 ||
      (settings.distanceMode == 4 && rangeSensor.fresh(now));
  snapshot.distanceValid = rangeSensor.fresh(now);
  snapshot.distanceMm = rangeSensor.distanceMm;
  snapshot.heightControlArmed = distanceControl.armed();
  snapshot.displayBrightness = screenBrightness;
  const auto lightAlert = monitorService.lightAlertSnapshot();
  snapshot.lightMessageActive = lightAlert.enabled && lightAlert.lightValid &&
      lightAlert.activeCount > 0 && snapshot.illuminanceValid;
  if (snapshot.lightMessageActive)
    strlcpy(snapshot.lightMessage, lightAlert.firstText, sizeof(snapshot.lightMessage));
  monitorService.formatClock(snapshot.clock, sizeof(snapshot.clock));
  display.submit(snapshot);
  displayFramePending = display.pending();
#else
  char line[64];
  const bool english=monitorService.displayState().language==ui_language::Choice::English;
  display.clearBuffer();
  display.setFont(u8g2_font_6x12_t_cyrillic);
  // Keep live readings visible; network/setup details belong to the web/USB UI.
  const bool statusFresh = s8MeterStatusKnown && now - lastS8DiagnosticMs <= 35000;
  const bool rawFresh = s8.fresh(now);
  const bool usable = statusFresh && s8MeterStatus == 0 && rawFresh && s8.ppm <= 10000;
  if (!statusFresh) {
    display.drawStr(0, 10, "RAW  STATUS?");
  } else if (s8MeterStatus != 0) {
    snprintf(line, sizeof(line), "RAW  ERR:%04X", unsigned(s8MeterStatus));
    display.drawStr(0, 10, line);
  } else if (rawFresh && s8.ppm > 10000) {
    display.drawStr(0, 10, "RAW  RANGE");
  } else {
    display.drawUTF8(0, 10, english ? "CO2 / climate" : "CO2 / климат");
  }
  char clockText[6];
  monitorService.formatClock(clockText, sizeof(clockText));
  display.setFont(u8g2_font_5x8_tr);
  display.drawStr(127 - display.getStrWidth(clockText), 9, clockText);
  display.setFont(u8g2_font_6x12_t_cyrillic);
  // Diagnostic view retains the unchanged unsigned word even when the sensor
  // reports an error. RAW/error remains visible; only usable readings get ppm.
  if (rawFresh) {
    display.setFont(u8g2_font_logisoso24_tn);
    snprintf(line, sizeof(line), "%u", unsigned(s8.ppm));
    display.drawStr(0, 36, line);
  } else {
    display.drawStr(0, 32, "---");
  }
  display.setFont(u8g2_font_6x12_t_cyrillic);
  if (usable) display.drawStr(92, 35, "ppm");
  if (sht.fresh(now)) {
    snprintf(line, sizeof(line), "T:%5.1fC RH:%5.1f%%", sht.temperatureC, sht.humidityRH);
  } else {
    snprintf(line, sizeof(line), "T: --.-C  RH: --.-%%");
  }
  display.drawStr(0, 49, line);
  // Both pressure units fit together at 5 px/glyph on the 128-pixel OLED.
  display.setFont(u8g2_font_5x8_t_cyrillic);
  if (bmp.fresh(now)) {
    snprintf(line, sizeof(line), english ? "%.1fhPa %.1fmmHg" : "%.1fгПа %.1fмм рт.ст.",
             bmp.pressurePa / 100.0f, bmp.pressurePa / 133.322387415f);
  } else {
    snprintf(line, sizeof(line), "%s", english ? "--.-hPa --.-mmHg" : "--.-гПа --.-мм рт.ст.");
  }
  display.drawUTF8(0, 63, line);
  // Software I2C is relatively slow on this board. Send one tile row per
  // loop so the sensors are serviced between display transfers.
  displayNextRow = 0;
  displayFramePending = true;
#endif
}

void serviceDistanceControl(uint32_t now) {
#if NITROID_OTA
  if(monitorService.otaView().active()){distanceControl=DistanceControl{};return;}
#endif
  if(monitorService.networkState().setupVisible){distanceControl=DistanceControl{};return;}
  const auto settings = monitorService.displayState();
  const bool wasArmed = distanceControl.armed();
  const bool wasFrozen = distanceControl.frozen();
  const auto result = distanceControl.step(rangeSensor.sampleCount, rangeSensor.lastSampleMs,
      rangeSensor.fresh(now), rangeSensor.rawDistanceMm, now,
      settings.on, settings.gestureBrightness, settings.gestureScreen,
      screenBrightness, settings.revision,
      rangeSensor.ready && rangeSensor.enabled() && rangeSensor.active());
  bool applied = false;
  if (result.action == DistanceControl::Action::Brightness)
    applied = monitorService.setBrightnessFromDistance(result.brightness, settings.revision);
  else if (result.action == DistanceControl::Action::Toggle)
    applied = monitorService.toggleScreenFromDistance(settings.revision);
  if (result.armed != wasArmed || distanceControl.frozen() != wasFrozen ||
      result.action != DistanceControl::Action::None) {
    Serial0.printf("HAND ms=%lu armed=%u frozen=%u action=%u level=%u applied=%u mm=%u valid=%u status=%u sample=%lu age_ms=%lu\r\n",
      (unsigned long)now, unsigned(result.armed), unsigned(distanceControl.frozen()),
      unsigned(result.action), unsigned(result.brightness), unsigned(applied),
      unsigned(rangeSensor.rawDistanceMm), unsigned(rangeSensor.ready && rangeSensor.valid),
      unsigned(rangeSensor.rawRangeStatus), (unsigned long)rangeSensor.sampleCount,
      (unsigned long)(now - rangeSensor.lastSampleMs));
    if (result.armed != wasArmed) lastScreenMs = now - 1000;
  }
}

void serviceDisplay() {
  if (s8.busy()) return;
#if HT501_USE_TFT && HT501_TFT_35
#if NITROID_OTA
  const auto otaView=monitorService.otaView();
  if(otaView.active()){
    if(!screenOn){screenOn=true;display.setPower(true);}
    if(screenBrightness!=40){screenBrightness=40;display.setBrightness(40);}
    updateDisplayLanguage();
    display.showOta(otaView.code,otaView.progress);
    displayFramePending=display.serviceOneStrip();
    return;
  }
  if(display.otaActive()){display.showOta(0,-1);drawScreen(millis());}
#endif
  const auto network=monitorService.networkState();
  if(network.setupVisible) {
    if(!screenOn){screenOn=true;display.setPower(true);}
    if(screenBrightness!=40){screenBrightness=40;display.setBrightness(40);}
    updateDisplayLanguage();
    display.showWifiSetup(network.setupSsid,network.setupPassword,network.setupIp);
    monitorService.publishDisplayRuntime(40,false);
    const uint32_t started=millis();
    displayFramePending=display.serviceOneStrip();
    const uint32_t duration=millis()-started;
    if(duration>maxDisplaySliceMs)maxDisplaySliceMs=duration;
    return;
  }
  if(display.wifiSetupActive()){display.endWifiSetup();drawScreen(millis());}
#endif
  const auto settings = monitorService.displayState();
  const uint32_t now = millis();
  bool pwmAvailable = false;
#if HT501_USE_TFT
  pwmAvailable = display.brightnessAvailable();
#endif
  const auto brightness = displayControl.update(now, settings.brightness,
      settings.autoBrightness, pwmAvailable, light.fresh(now), light.lux,
      settings.autoMinBrightness);
  monitorService.publishDisplayRuntime(settings.on ? brightness.percent : 0,
                                      brightness.automatic);
  if (settings.on != screenOn) {
    screenOn = settings.on;
#if HT501_USE_TFT
    display.setPower(screenOn);
#else
    display.setPowerSave(screenOn ? 0 : 1);
#endif
    if (!screenOn) displayFramePending = false;
    else drawScreen(millis());
  }
  if (brightness.percent != screenBrightness) {
    screenBrightness = brightness.percent;
#if HT501_USE_TFT
    display.setBrightness(screenBrightness);
#else
    display.setContrast(uint8_t((uint16_t(screenBrightness) * 254 + 50) / 100 + 1));
#endif
  }
#if HT501_USE_TFT && HT501_TFT_35 && HT501_TFT_COLOR_TEST
  if (requestedPaletteAction >= 0) {
    const int8_t action = requestedPaletteAction;
    requestedPaletteAction = -1;
    paletteCycle = action == 2;
    if (action == 0) {
      display.showColorTest(false);
      drawScreen(millis());
    } else if (action != 3) {
      display.setColorTestPage(0);
      display.showColorTest(true);
    }
    lastPalettePageMs = millis();
    displayFramePending = display.pending();
    Serial0.printf("TFT_TEST active=%u cycle=%u page=%u mode=%u\r\n", unsigned(display.colorTestActive()),
                   unsigned(paletteCycle), unsigned(display.colorTestPage()), unsigned(display.colorTestMode()));
  }
  if (requestedPaletteMode >= 0) {
    display.setColorTestMode(uint8_t(requestedPaletteMode));
    requestedPaletteMode = -1;
    displayFramePending = display.pending();
    Serial0.printf("TFT_MODE applied=%u\r\n", unsigned(display.colorTestMode()));
  }
  if (requestedPalettePage >= 0) {
    paletteCycle = false;
    display.setColorTestPage(uint8_t(requestedPalettePage));
    display.showColorTest(true);
    requestedPalettePage = -1;
    displayFramePending = display.pending();
    Serial0.printf("TFT_PAGE frozen=%u\r\n", unsigned(display.colorTestPage()));
  }
  if (screenOn && paletteCycle && display.colorTestActive() && !display.pending() && millis()-lastPalettePageMs >= 3000) {
    display.setColorTestPage((display.colorTestPage()+1) % 8);
    lastPalettePageMs = millis();
    displayFramePending = display.pending();
    Serial0.printf("TFT_PAGE page=%u ms=%lu\r\n", unsigned(display.colorTestPage()), (unsigned long)lastPalettePageMs);
  }
#endif
  if (!screenOn || !displayFramePending) return;
  const uint32_t started = millis();
#if HT501_USE_TFT
  displayFramePending = display.serviceOneStrip();
#else
  display.updateDisplayArea(0, displayNextRow, 16, 1);
#endif
  const uint32_t duration = millis() - started;
  if (duration > maxDisplaySliceMs) maxDisplaySliceMs = duration;
#if !HT501_USE_TFT
  if (++displayNextRow == 8) displayFramePending = false;
#endif
}

void publishReadings(uint32_t now) {
  monitor::Sample sample;
  const bool healthy = s8MeterStatusKnown && now - lastS8DiagnosticMs <= 35000 && s8MeterStatus == 0;
  sample.co2Raw = s8.ppm;
  sample.co2Valid = healthy && s8.fresh(now) && s8.ppm <= 10000;
  sample.co2Error = s8MeterStatusKnown ? s8MeterStatus : 0xFFFF;
  sample.co2Age = s8.okCount ? (now - s8.lastGoodMs) / 1000 : UINT32_MAX;
  sample.temperature = sht.temperatureC;
  sample.humidity = sht.humidityRH;
  sample.pressurePa = bmp.pressurePa;
  sample.temperatureValid = sample.humidityValid = sht.fresh(now);
  sample.pressureValid = bmp.fresh(now);
  sample.temperatureAge = sample.humidityAge = sht.okCount ? (now - sht.lastGoodMs) / 1000 : UINT32_MAX;
  sample.pressureAge = bmp.okCount ? (now - bmp.lastGoodMs) / 1000 : UINT32_MAX;
  sample.vocIndex=gasSensor.vocIndex;
  sample.noxIndex=gasSensor.noxIndex;
  sample.vocValid=gasSensor.vocValid&&gasSensor.fresh(now);
  sample.noxValid=gasSensor.noxValid&&gasSensor.fresh(now);
  sample.illuminanceLux=light.lux;
  sample.illuminanceValid=light.fresh(now);
  monitorService.publish(sample);
  monitor::OpticalState optical;
  optical.lightPresent = light.present;
  optical.lightValid = light.fresh(now);
  optical.lux = light.lux;
  optical.lightRaw = light.raw;
  optical.lightErrors = light.ioErrors;
  strlcpy(optical.lightStatus, light.status(), sizeof(optical.lightStatus));
  strlcpy(optical.gestureStatus, "not installed", sizeof(optical.gestureStatus));
  optical.distancePresent = rangeSensor.present;
  optical.distanceReady = rangeSensor.ready;
  optical.distanceRunning = rangeSensor.active();
  optical.distanceValid = rangeSensor.fresh(now);
  optical.distanceMm = rangeSensor.distanceMm;
  optical.distanceLastGoodMs = rangeSensor.lastGoodMs;
  optical.rangeStatus = rangeSensor.rawRangeStatus;
  optical.distanceErrors = rangeSensor.ioErrors;
  optical.distanceTimeouts = rangeSensor.timeoutCount;
  optical.distanceCount = rangeSensor.okCount;
  strlcpy(optical.distanceStatus, rangeSensor.status(), sizeof(optical.distanceStatus));
  monitorService.publishOptics(optical);
  monitor::GasState gas;
  gas.present = gasSensor.present;
  gas.ready = gasSensor.ready;
  gas.vocValid = gasSensor.vocValid && gasSensor.fresh(now);
  gas.noxValid = gasSensor.noxValid && gasSensor.fresh(now);
  gas.compensated = gasSensor.compensated;
  gas.vocIndex = gasSensor.vocIndex;
  gas.noxIndex = gasSensor.noxIndex;
  gas.rawVoc = gasSensor.rawVoc;
  gas.rawNox = gasSensor.rawNox;
  gas.lastGoodMs = gasSensor.lastGoodMs;
  gas.okCount = gasSensor.okCount;
  gas.ioErrors = gasSensor.ioErrors;
  gas.crcErrors = gasSensor.crcErrors;
  strlcpy(gas.status, gasSensor.status(), sizeof(gas.status));
  monitorService.publishGas(gas);
}

void logRawReadings() {
  if (s8.requestCount != loggedS8Request) {
    loggedS8Request = s8.requestCount;
    Serial0.printf("QUERY_S8 ms=%lu n=%lu hex=", (unsigned long)millis(), (unsigned long)s8.requestCount);
    for (size_t i = 0; i < s8.lastRequestLength; ++i) Serial0.printf("%02X", unsigned(s8.lastRequest[i]));
    Serial0.println();
  }
  if (s8.rxCaptureCount != loggedRxCapture) {
    loggedRxCapture = s8.rxCaptureCount;
    Serial0.printf("RX_S8 ms=%lu n=%lu len=%u hex=", (unsigned long)millis(),
                   (unsigned long)s8.rxCaptureCount, unsigned(s8.lastRxLength));
    for (size_t i = 0; i < s8.lastRxLength; ++i) Serial0.printf("%02X", unsigned(s8.lastRx[i]));
    Serial0.printf(" status=%s\r\n", s8.status());
  }
  if (s8.okCount != loggedS8Count) {
    loggedS8Count = s8.okCount;
    Serial0.printf("RAW_S8 ms=%lu n=%lu hex=", (unsigned long)millis(), (unsigned long)s8.okCount);
    for (uint8_t b : s8.lastFrame) Serial0.printf("%02X", unsigned(b));
    Serial0.printf(" ppm=%u\r\n", unsigned(s8.ppm));
  }
  if (sht.okCount != loggedShtCount) {
    loggedShtCount = sht.okCount;
    Serial0.printf("RAW_SHT ms=%lu n=%lu addr=0x%02X hex=", (unsigned long)millis(),
                   (unsigned long)sht.okCount, unsigned(sht.address));
    for (uint8_t b : sht.lastFrame) Serial0.printf("%02X", unsigned(b));
    Serial0.printf(" t=%.2f rh=%.2f\r\n", sht.temperatureC, sht.humidityRH);
  }
  if (bmp.okCount != loggedBmpCount) {
    loggedBmpCount = bmp.okCount;
    Serial0.printf("RAW_BMP ms=%lu n=%lu addr=0x%02X id=0x%02X hex=", (unsigned long)millis(),
                   (unsigned long)bmp.okCount, unsigned(bmp.address), unsigned(bmp.chipId));
    for (uint8_t b : bmp.lastFrame) Serial0.printf("%02X", unsigned(b));
    Serial0.printf(" p_pa=%.2f t=%.2f\r\n", bmp.pressurePa, bmp.temperatureC);
  }
}

void logStatus(uint32_t now) {
  Serial0.printf("STAT ms=%lu s8=%s s8_fresh=%u ppm=%u s8_q=%lu s8_ok=%lu s8_crc=%lu s8_timeout=%lu s8_proto=%lu "
                 "s8_bytes=%lu s8_discard=%lu s8_fn=%02X s8_rx_level=%d "
                 "sht=%s sht_fresh=%u addr=0x%02X t=%.2f rh=%.2f sht_ok=%lu sht_io=%lu sht_crc=%lu sda=%d scl=%d "
                 "bmp=%s bmp_fresh=%u bmp_addr=0x%02X bmp_id=0x%02X p_hpa=%.2f p_mmhg=%.2f t_bmp=%.2f bmp_ok=%lu bmp_io=%lu "
                 "loop_gap_max=%lu oled_slice_max=%lu\r\n",
                 (unsigned long)now, s8.status(), unsigned(s8.fresh(now)), unsigned(s8.ppm),
                 (unsigned long)s8.requestCount, (unsigned long)s8.okCount,
                 (unsigned long)s8.crcErrors, (unsigned long)s8.timeouts, (unsigned long)s8.protocolErrors,
                 (unsigned long)s8.rxByteCount, (unsigned long)s8.discardedBytes,
                 unsigned(s8.requestedFunction()), gpio_get_level(GPIO_NUM_1),
                 shtBusReady ? sht.status() : "BUS_INIT_FAILED", unsigned(sht.fresh(now)), unsigned(sht.address),
                 sht.temperatureC, sht.humidityRH, (unsigned long)sht.okCount,
                 (unsigned long)sht.ioErrors, (unsigned long)sht.crcErrors,
                 gpio_get_level(GPIO_NUM_6), gpio_get_level(GPIO_NUM_7),
                 shtBusReady ? bmp.status() : "BUS_INIT_FAILED", unsigned(bmp.fresh(now)),
                 unsigned(bmp.address), unsigned(bmp.chipId), bmp.pressurePa / 100.0f,
                 bmp.pressurePa / 133.322387415f, bmp.temperatureC,
                 (unsigned long)bmp.okCount, (unsigned long)bmp.ioErrors,
                 (unsigned long)maxLoopGapMs, (unsigned long)maxDisplaySliceMs);
}

void setup() {
  boardLight.begin(); // GPIO8/GRB verified on this board; start dark.
  monitorService.setBoardLightAvailable(true);
  Serial0.setRxBufferSize(512);
  Serial0.setTxBufferSize(2048);
  Serial0.begin(115200, SERIAL_8N1, 20, 21);
  Serial0.println("\r\nBOOT HT501_Standalone 2026-12-17 tft35-ota");
#if NITROID_OTA
  Serial0.println(air_ota::Target);
#endif
  Serial0.println("PINS S8:ESP_RX=1 ESP_TX=10; SHT+BMP:SDA=6 SCL=7");
#if HT501_USE_TFT
#if HT501_TFT_PROBE35
  Serial0.println("DISPLAY diagnostic35 ID-only; MISO19; BL disconnected; COM USB only");
#elif HT501_TFT_35
  Serial0.println("DISPLAY ST7796 480x320 rotation1; SCK4 MOSI5 CS3 DC0 RST18; COM USB only");
#else
  Serial0.println("DISPLAY ST7789 240x280 rotation1; SCK4 MOSI5 CS3 DC0 RES18; COM USB only");
#endif
#else
  Serial0.println("DISPLAY OLED SDA4 SCL5 SW_I2C");
#endif
  Serial0.println("TEST shared I2C10000Hz internal pullups enabled; SHT CRC required; CO2 scale=x1");
  Serial0.println("BMP VCC+CSB=3V3 GND+SDO=GND; expected0x76 ID0x58; pressure is local, not sea-level corrected");
  Serial0.println("CONTROL BCAL400 only on explicit USB command; no calibration at boot; ABC unchanged");
  Serial0.println("CONTROL S8DIAG reads MeterStatus+CO2; OLED shows RAW+error for invalid readings");
  Serial0.println("HEALTH read-only S8 diagnostics at boot and every30s; OLED shows internal errors");
  Serial0.println("CONTROL WIFISETUP opens local setup AP; no Wi-Fi passwords in source");
  Serial0.println("CONTROL USB Wi-Fi setup available; credentials are never echoed");

#if HT501_USE_TFT
#if HT501_TFT_PROBE35
  display.begin();
  Serial0.println("DISPLAY_INIT diagnostic_only=1 image_disabled=1");
#else
  Serial0.printf("DISPLAY_INIT allocated=%u panel_readback=0\r\n", unsigned(display.begin()));
#endif
  monitorService.setDisplayBrightnessAvailable(display.brightnessAvailable());
  monitorService.setDisplayAutoAvailable(display.brightnessAvailable());
#else
  display.setI2CAddress(0x3C << 1);
  display.setBusClock(100000);
  display.begin();
  display.setContrast(96);
  display.setPowerSave(0);
#endif

  // Arduino-ESP32 3.3.12 enables internal pullups in its I2C driver.
  // Explicitly keep them enabled without replacing the peripheral pin modes.
  shtBusReady = Wire.begin(SHT_SDA_PIN, SHT_SCL_PIN, SHT_BUS_HZ);
  Wire.setTimeOut(40);
  gpio_pullup_en(GPIO_NUM_6);
  gpio_pullup_en(GPIO_NUM_7);
  Serial0.printf("SHT_BUS init=%u clock=%lu idle_sda=%d idle_scl=%d\r\n",
                 unsigned(shtBusReady), shtBusReady ? (unsigned long)Wire.getClock() : 0UL,
                 gpio_get_level(GPIO_NUM_6), gpio_get_level(GPIO_NUM_7));
  if (shtBusReady) {
    gasSensor.begin();
    // Stop a possibly powered SGP41 immediately after an ESP-only restart,
    // before other sensor initialization or network/filesystem work.
    gasSensor.tick(millis(), 25.0f, 50.0f, false);
    sht.begin(); bmp.begin(); light.begin();
    // Bounded startup only, before S8 requests and the HTTP worker exist.
    rangeSensor.begin(Wire, millis());
  }
  Serial0.printf("RANGE_INIT present=%u ready=%u status=%s\r\n", unsigned(rangeSensor.present), unsigned(rangeSensor.ready), rangeSensor.status());
  Serial0.println("OPTICS VEML7700=0x10 VL53L0X=0x29 SDA6 SCL7; APDS physically removed; distance hand control");
  Serial0.println("BOARD_LIGHT GPIO8 WS2812-compatible GRB; settings via web");
  Serial0.println("GAS SGP41=0x59 SDA6 SCL7; VOC/NOx indices; SHT30 compensation");

  Serial1.setRxBufferSize(512);
  Serial1.begin(9600, SERIAL_8N1, S8_RX_PIN, S8_TX_PIN);
  Serial0.printf("S8_UART init=%u baud=%lu\r\n", unsigned(bool(Serial1)), (unsigned long)Serial1.baudRate());
  gpio_dump_io_configuration(stdout, (1ULL << S8_RX_PIN) | (1ULL << S8_TX_PIN));
  const bool monitorReady = monitorService.begin();
  Serial0.printf("WEB_INIT ok=%u sensors_continue=1\r\n", unsigned(monitorReady));
  s8.begin();
  drawScreen(millis());
}

void loop() {
  const uint32_t loopStarted = millis();
#if NITROID_OTA
  monitorService.serviceOta(display.displayReady());
#endif
  rangeSensor.setEnabled(monitorService.displayState().distanceMode != 1);
  if (previousLoopMs && loopStarted - previousLoopMs > maxLoopGapMs)
    maxLoopGapMs = loopStarted - previousLoopMs;
  previousLoopMs = loopStarted;
  readConsole();
  s8.tick(millis());
  if (shtBusReady) sht.tick(millis());
  // Service UART again after a possibly timed-out I2C transaction.
  s8.tick(millis());
  // Keep extra I2C transactions out of the S8 response window.
  if (shtBusReady && !s8.busy()) bmp.tick(millis());
  s8.tick(millis());
  if (shtBusReady && !s8.busy()) {
    if (lightTurn) light.tick(millis()); else rangeSensor.tick(millis());
    lightTurn = !lightTurn;
  }
  s8.tick(millis());
  if (shtBusReady && (!s8.busy() || gasSensor.startupSafetyBusy())) {
    const uint32_t gasNow = millis();
    gasSensor.tick(gasNow, sht.temperatureC, sht.humidityRH, sht.fresh(gasNow));
  }
  s8.tick(millis());
  if (!s8.busy()) {
    const auto accent = monitorService.boardLightState();
    const uint32_t accentNow = millis();
    const bool co2Usable = s8MeterStatusKnown && accentNow - lastS8DiagnosticMs <= 35000 &&
        s8MeterStatus == 0 && s8.fresh(accentNow) && s8.ppm <= co2_indicator::MaximumValidPpm;
    boardLight.apply(accent.on, accent.brightness, accent.color, accent.mode, co2Usable, s8.ppm);
  }
  logRawReadings();
  if (calibrationRequested && !s8.busy() && !gasSensor.startupSafetyBusy()) {
    performRequestedCalibration();
    return;
  }
  if ((diagnosticsRequested || millis() - lastS8DiagnosticMs >= 30000) && !s8.busy() && !gasSensor.startupSafetyBusy()) {
    performS8Diagnostics();
    return;
  }
  uint32_t now = millis();
  serviceDistanceControl(now);
  if (now - lastLightRulesMs >= 250) {
    lastLightRulesMs = now;
    monitorService.evaluateLightRules(now, light.fresh(now), light.lux);
  }
  if (now - lastPublishMs >= 1000) {
    lastPublishMs = now;
    publishReadings(now);
  }
  if (now - lastLogMs >= 1000) {
    lastLogMs = now;
    logStatus(now);
    Serial0.printf("GAS ms=%lu present=%u ready=%u fresh=%u status=%s voc=%u voc_valid=%u nox=%u nox_valid=%u raw_voc=%u raw_nox=%u compensated=%u ok=%lu io=%lu crc=%lu gaps=%lu resets=%lu\r\n",
      (unsigned long)now, unsigned(gasSensor.present), unsigned(gasSensor.ready),
      unsigned(gasSensor.fresh(now)), gasSensor.status(), unsigned(gasSensor.vocIndex),
      unsigned(gasSensor.vocValid), unsigned(gasSensor.noxIndex), unsigned(gasSensor.noxValid),
      unsigned(gasSensor.rawVoc), unsigned(gasSensor.rawNox), unsigned(gasSensor.compensated),
      (unsigned long)gasSensor.okCount, (unsigned long)gasSensor.ioErrors, (unsigned long)gasSensor.crcErrors,
      (unsigned long)gasSensor.sampleGapCount, (unsigned long)gasSensor.algorithmResetCount);
    Serial0.printf("OPTICS ms=%lu veml=%s fresh=%u lux=%.2f raw=%u io=%lu\r\n",
      (unsigned long)now, light.status(), unsigned(light.fresh(now)), light.lux,
      unsigned(light.raw), (unsigned long)light.ioErrors);
    Serial0.printf("RANGE ms=%lu present=%u ready=%u valid=%u mm=%u raw_status=%u ok=%lu io=%lu timeout=%lu samples=%lu enabled=%u active=%u mode=%u status=%s\r\n",
      (unsigned long)now, unsigned(rangeSensor.present), unsigned(rangeSensor.ready),
      unsigned(rangeSensor.fresh(now)), unsigned(rangeSensor.distanceMm),
      unsigned(rangeSensor.rawRangeStatus), (unsigned long)rangeSensor.okCount,
      (unsigned long)rangeSensor.ioErrors, (unsigned long)rangeSensor.timeoutCount,
      (unsigned long)rangeSensor.sampleCount, unsigned(rangeSensor.enabled()),
      unsigned(rangeSensor.active()), unsigned(monitorService.displayState().distanceMode), rangeSensor.status());
  }
  if (!displayFramePending && now - lastScreenMs >= (distanceControl.armed() ? 250U : 1000U)) {
    lastScreenMs = now;
    drawScreen(now);
  }
  serviceDisplay();
  delay(1);
}
