#pragma once

#include <Arduino.h>
#include <SPI.h>
#ifndef HT501_TFT_35
#define HT501_TFT_35 0
#endif
// Optional factory-style palette test; omit it from the normal firmware.
#ifndef HT501_TFT_COLOR_TEST
#define HT501_TFT_COLOR_TEST 0
#endif
#if HT501_TFT_35
#include <Adafruit_ST7796S.h>
#include "src/qrcodegen/qrcodegen.h"
#else
#include <Adafruit_ST7789.h>
#endif
#include <U8g2_for_Adafruit_GFX.h>
#include <math.h>
#include "Co2Indicator.h"
#include "PressureWeather.h"
#ifndef HT501_TFT_PROBE35
#define HT501_TFT_PROBE35 0
#endif
#if HT501_TFT_PROBE35
#include "DisplayProbe.h"
#endif

// Enable only after verifying that BLK is a logic input, not the LED supply.
#ifndef TFT_BL_PIN
#define TFT_BL_PIN -1
#endif

struct TftSnapshot {
  uint16_t co2Raw = 0, co2Error = 0xffff;
  bool co2Fresh = false, co2StatusKnown = false, co2Usable = false;
  float temperatureC = 0, humidityRH = 0, pressurePa = 0;
  bool climateValid = false, pressureValid = false;
  bool pressureMmhg = false;
  bool pressureSeaLevel = false;
  float pressureDelta3hHpa = NAN;
  bool pressureTrendValid = false;
  float illuminanceLux = 0;
  bool illuminanceValid = false;
  bool gasPresent = false, gasReady = false, gasFresh = false, gasWarming = false;
  bool vocValid = false, noxValid = false;
  uint16_t vocIndex = 0, noxIndex = 0;
  bool lightMessageActive = false;
  char lightMessage[129]{};
  bool heightControlArmed = false;
  uint8_t displayBrightness = 0;
  bool distanceProbe = false, distanceValid = false;
  uint16_t distanceMm = 0;
  char clock[6] = "--:--";
};

class TftDisplay {
 public:
  TftDisplay() : lcd_(&SPI, 3, 0, 18), strip_(Width, StripHeight) {}

  bool begin() {
#if HT501_TFT_PROBE35
    probeMainDisplay();
    return false;  // Keep all drawing disabled until the real controller is known.
#else
    if (!strip_.getBuffer()) return false;
    SPI.begin(4, -1, 5, 3); // SCK, unused MISO, MOSI, CS; USB COM remains usable.
#if HT501_TFT_35
    lcd_.init(320, 480, 0, 0, ST7796S_BGR);
    // Current diagnostic baseline. The library maps invertDisplay(false)
    // to INVON; send the controller command explicitly to avoid ambiguity.
    lcd_.sendCommand(ST77XX_INVOFF);
    lcd_.setRotation(1);   // 480 x 320; final enclosure orientation, 180 degrees from the bench setup.
#else
    lcd_.init(240, 280);
    lcd_.setRotation(1);   // Visible landscape area: 280 x 240.
#endif
    lcd_.setSPISpeed(20000000);
    lcd_.fillScreen(Background);
    text_.begin(strip_);
    text_.setFontMode(1);
#if TFT_BL_PIN >= 0
    backlightReady_ = ledcAttach(TFT_BL_PIN, 5000, 8);
    applyBacklight();
#endif
    ready_ = true;
    invalidate();
    return true;
#endif
  }

  void submit(const TftSnapshot &snapshot) {
    frame_ = snapshot;
    frame_.clock[5] = 0;
    frame_.lightMessage[sizeof(frame_.lightMessage)-1] = 0;
#if HT501_TFT_35
    if (wifiSetup_ || otaActive()) return; // Preserve a prompt during a sensor refresh.
#endif
    calibration_ = false;
    nextStrip_ = 0;
    framePending_ = true;
  }

  bool pending() const { return ready_ && powered_ && framePending_; }

  // Call only from the main sensor loop, outside an active S8 transaction.
  // RGB565 stripe: 8,960 bytes for 1.69", 15,360 for 3.5"; no full framebuffer.
  bool serviceOneStrip() {
    if (!pending()) return false;
    stripY_ = nextStrip_ * StripHeight;
    strip_.fillScreen(Background);
#if HT501_TFT_35
    if (otaActive()) renderOta();
    else if (wifiSetup_) renderWifiSetup();
    else
#endif
    if (calibration_) renderCalibration();
#if HT501_TFT_35 && HT501_TFT_COLOR_TEST
    else if (colorTest_) renderColorTest();
#endif
    else renderReadings();
    const uint32_t hash = stripeHash();
    const uint32_t bit = uint32_t(1u) << nextStrip_;
    if (!(validStripes_ & bit) || hashes_[nextStrip_] != hash) {
      lcd_.drawRGBBitmap(0, stripY_, strip_.getBuffer(), Width, StripHeight);
#if HT501_TFT_35 && HT501_TFT_COLOR_TEST
      if (colorTest_ && !calibration_ && !wifiSetup_ && colorPage_ == 0) paintDirectTestRow();
#endif
      hashes_[nextStrip_] = hash;
      validStripes_ |= bit;
    }
    if (++nextStrip_ == StripCount) framePending_ = false;
    return pending();
  }

  void setPower(bool on) {
    if (powered_ == on) return;
    powered_ = on;
    applyBacklight();
    if (ready_) lcd_.enableDisplay(on);
    if (on) invalidate();
  }

  void setBrightness(uint8_t percent) {
    brightness_ = constrain(percent, 1, 100);
    applyBacklight();
  }

  bool brightnessAvailable() const { return backlightReady_; }

  // Only the main loop renders the display. A language change restarts the
  // current frame, including a setup QR or calibration already on screen.
  void setEnglish(bool english, bool languageSet = true) {
    if (english_ == english && languageSet_ == languageSet) return;
    english_ = english;
    languageSet_ = languageSet;
    invalidate();
  }

  // Main-loop-only: generate once when credentials change, then use the normal
  // bounded stripe service. Return indicates QR availability; the manual setup
  // details remain visible if the escaped payload exceeds Version 4-M capacity.
  // Caller owns the temporary power/brightness override and restores it on exit.
  bool displayReady() const { return ready_; }
#if HT501_TFT_35
  bool otaActive() const { return otaPin_ || otaPercent_>=0; }
  void showOta(uint32_t pin, int percent) {
    if(otaPin_==pin && otaPercent_==percent)return;
    const bool phaseChange=otaPin_!=pin || (otaPercent_<0)!=(percent<0);
    otaPin_=pin;otaPercent_=percent;
    if(phaseChange || !framePending_)invalidate();
  }
#endif
  bool showWifiSetup(const char* ssid, const char* password, const char* setupIp) {
#if HT501_TFT_35
    if (!ssid || !password || !setupIp || !*ssid || !*setupIp ||
        boundedLength(ssid, sizeof(setupSsid_)) >= sizeof(setupSsid_) ||
        boundedLength(password, sizeof(setupPassword_)) >= sizeof(setupPassword_) ||
        boundedLength(password, sizeof(setupPassword_)) < 8 ||
        boundedLength(setupIp, sizeof(setupIp_)) >= sizeof(setupIp_)) {
      endWifiSetup();
      return false;
    }
    if (wifiSetup_ && !strcmp(ssid, setupSsid_) && !strcmp(password, setupPassword_) &&
        !strcmp(setupIp, setupIp_)) return setupQrValid_;
    strlcpy(setupSsid_, ssid, sizeof(setupSsid_));
    strlcpy(setupPassword_, password, sizeof(setupPassword_));
    strlcpy(setupIp_, setupIp, sizeof(setupIp_));
    uint8_t temporary[qrcodegen_BUFFER_LEN_FOR_VERSION(4)]{};
    size_t length = 0;
    bool fits = appendQrText(temporary, sizeof(temporary), length, "WIFI:T:WPA;S:", false) &&
      appendQrText(temporary, sizeof(temporary), length, ssid, true) &&
      appendQrText(temporary, sizeof(temporary), length, ";P:", false) &&
      appendQrText(temporary, sizeof(temporary), length, password, true) &&
      appendQrText(temporary, sizeof(temporary), length, ";;", false);
    setupQrValid_ = fits && qrcodegen_encodeBinary(temporary, length, setupQr_,
      qrcodegen_Ecc_MEDIUM, 4, 4, qrcodegen_Mask_AUTO, false);
    memset(temporary, 0, sizeof(temporary));
    wifiSetup_ = true;
    calibration_ = false;
#if HT501_TFT_COLOR_TEST
    colorTest_ = false;
#endif
    invalidate();
    return setupQrValid_;
#else
    (void)ssid; (void)password; (void)setupIp;
    return false;
#endif
  }

  void endWifiSetup() {
#if HT501_TFT_35
    if (!wifiSetup_) return;
    wifiSetup_ = setupQrValid_ = false;
    memset(setupSsid_, 0, sizeof(setupSsid_));
    memset(setupPassword_, 0, sizeof(setupPassword_));
    memset(setupIp_, 0, sizeof(setupIp_));
    memset(setupQr_, 0, sizeof(setupQr_));
    calibration_ = false;
    invalidate();
#endif
  }
  bool wifiSetupActive() const {
#if HT501_TFT_35
    return wifiSetup_;
#else
    return false;
#endif
  }

#if HT501_TFT_35
#if HT501_TFT_COLOR_TEST
  // Diagnostic controls: call from the sensor loop outside an S8 request.
  // They do not change NVS, sensor configuration or the backlight circuit.
  void showColorTest(bool enabled) {
    colorTest_ = enabled;
    calibration_ = false;
    invalidate();
  }
  bool colorTestActive() const { return colorTest_; }
  uint8_t colorTestMode() const { return colorMode_; }
  uint8_t colorTestPage() const { return colorPage_; }
  bool setColorTestPage(uint8_t page) {
    if (page > 7) return false;
    colorPage_ = page;
    invalidate();
    return true;
  }
  bool setColorTestMode(uint8_t mode) {
    if (mode > 3 || !ready_) return false;
    colorMode_ = mode;
    // Rotation 3 is retained; bit 3 chooses BGR vs RGB.
    uint8_t madctl = 0xe0 | ((mode & 1) ? 0x00 : 0x08);
    lcd_.sendCommand(ST77XX_MADCTL, &madctl, 1);
    lcd_.sendCommand((mode & 2) ? ST77XX_INVON : ST77XX_INVOFF);
    invalidate();
    return true;
  }
#else
  void showColorTest(bool) {}
  bool colorTestActive() const { return false; }
  uint8_t colorTestMode() const { return 0; }
  uint8_t colorTestPage() const { return 0; }
  bool setColorTestPage(uint8_t) { return false; }
  bool setColorTestMode(uint8_t) { return false; }
#endif
#endif

  // Only changes the illustration. It sends no command to any sensor.
  void showCalibration() {
    calibration_ = true;
#if HT501_TFT_35 && HT501_TFT_COLOR_TEST
    colorTest_ = false;
#endif
    invalidate();
  }

 private:
#if HT501_TFT_35
  static constexpr int16_t Width = 480, Height = 320, StripHeight = 16;
#else
  static constexpr int16_t Width = 280, Height = 240, StripHeight = 16;
#endif
  static constexpr uint8_t StripCount = Height / StripHeight;
  static_assert(Height % StripHeight == 0 && StripCount <= 32, "Invalid stripe geometry");
#if HT501_TFT_35
  // Black fills avoid a blue tint from the former navy palette.
  static constexpr uint16_t Background = 0x0000, Card = 0x0000;
  static constexpr uint16_t Text = 0xffff, Muted = 0xbdf7, Divider = 0x4208;
  static constexpr uint16_t TemperatureColor = 0xffe0, HumidityColor = 0x05ff;
  static constexpr uint16_t Co2Low = 0x07e0, Co2High = 0xf800;
#else
  static constexpr uint16_t Background = 0x0864, Card = 0x10e7;
  static constexpr uint16_t Text = 0xe79e, Muted = 0x84b4, Divider = 0x218b;
  static constexpr uint16_t Teal = 0x3e78, TemperatureColor = 0xfd0c, HumidityColor = 0x64df;
#endif
  static constexpr uint16_t Error = 0xfb71;
#if HT501_TFT_35
  Adafruit_ST7796S lcd_;
#else
  Adafruit_ST7789 lcd_;
#endif
  GFXcanvas16 strip_;
  U8G2_FOR_ADAFRUIT_GFX text_;
  TftSnapshot frame_;
  uint32_t hashes_[StripCount]{};
  uint32_t validStripes_ = 0;
  uint8_t nextStrip_ = 0, brightness_ = 38;
  int16_t stripY_ = 0;
  bool framePending_ = false, powered_ = true, ready_ = false;
  bool calibration_ = false, backlightReady_ = false;
  bool english_ = false, languageSet_ = true;

  const char* tr(const char* ru, const char* en) const {
    return english_ ? en : ru;
  }
#if HT501_TFT_35
  bool wifiSetup_ = false, setupQrValid_ = false;
  uint32_t otaPin_=0;
  int otaPercent_=-1;
  char setupSsid_[33]{}, setupPassword_[64]{}, setupIp_[16]{};
  uint8_t setupQr_[qrcodegen_BUFFER_LEN_FOR_VERSION(4)]{};
#endif
#if HT501_TFT_35 && HT501_TFT_COLOR_TEST
  bool colorTest_ = false;
  uint8_t colorMode_ = 0, colorPage_ = 0;
#endif

  void invalidate() {
    validStripes_ = 0;
    nextStrip_ = 0;
    framePending_ = true;
  }

  void applyBacklight() {
#if TFT_BL_PIN >= 0
    if (backlightReady_) {
      const uint32_t duty = powered_ ? (uint32_t(brightness_) * 255 + 50) / 100 : 0;
      ledcWrite(TFT_BL_PIN, duty);
    }
#endif
  }

#if HT501_TFT_35
  static size_t boundedLength(const char* text, size_t limit) {
    size_t n = 0;
    while (n < limit && text[n]) ++n;
    return n;
  }
  static bool appendQrText(uint8_t* out, size_t capacity, size_t& used,
                           const char* text, bool escape) {
    while (*text) {
      const char c = *text++;
      const bool special = escape && (c == '\\' || c == ';' || c == ':' || c == ',' || c == '"');
      if (used + (special ? 2 : 1) > capacity) return false;
      if (special) out[used++] = '\\';
      out[used++] = uint8_t(c);
    }
    return true;
  }
  void setupValue(int16_t baseline, const char* value, uint8_t maxLines) {
    // Generated AP credentials are ASCII. Avoid splitting a future UTF-8 SSID
    // in the middle of a character, without adding another font or allocation.
    const char* cursor = value;
    for (uint8_t row = 0; row < maxLines && *cursor; ++row) {
      char part[65]{};
      size_t used = 0;
      uint8_t characters = 0;
      while (*cursor && characters < 23 && used + 4 < sizeof(part)) {
        part[used++] = *cursor++;
        while (*cursor && (uint8_t(*cursor) & 0xc0) == 0x80 && used + 1 < sizeof(part))
          part[used++] = *cursor++;
        ++characters;
      }
      label(278, baseline + row * 15, part);
    }
  }
  void renderOta() {
    label(26,38,"Nitroid Air",Muted);
    label(454,38,"Wi-Fi",Muted,u8g2_font_8x13_t_cyrillic,true);
    card(24,62,432,192);
    char n[12];
    if(otaPin_) {
      label(48,98,tr("Код обновления прошивки", "Firmware update code"));
      snprintf(n,sizeof n,"%06lu",(unsigned long)otaPin_);
      boldNumber(48,187,n,Text,u8g2_font_logisoso62_tn);
      label(48,228,tr("Введите код в браузере в течение 2 минут", "Enter in your browser within 2 minutes"),Muted);
      label(26,289,tr("Не запрашивали код? Ничего не делайте.", "Did not request a code? Ignore this screen."),Muted);
    } else {
      label(48,100,otaPercent_==100?tr("Перезапуск прибора", "Restarting monitor"):tr("Обновление прошивки", "Updating firmware"));
      snprintf(n,sizeof n,"%d",otaPercent_);
      boldNumber(48,182,n,Text,u8g2_font_logisoso62_tn);
      label(177,181,"%",Muted);
      if(intersects(213,8)){
        strip_.fillRect(48,213-stripY_,382,8,Divider);
        if(otaPercent_)strip_.fillRect(48,213-stripY_,382*otaPercent_/100,8,HumidityColor);
      }
      label(26,289,tr("Не отключайте питание", "Keep power connected"),Muted);
    }
  }
  void renderWifiSetup() {
    // A new device does not know the phone's language until it connects.
    label(16, 23, languageSet_ ? tr("Настройка Wi-Fi", "Wi-Fi setup") : "Настройка Wi-Fi / Wi-Fi setup");
    label(16, 43, languageSet_ ? tr("Сканируйте QR камерой телефона", "Scan the QR code with your phone")
                               : "Сканируйте QR / Scan QR with your phone", Muted);
    // 33 modules + a four-module quiet zone on EVERY edge, at 6 px/module.
    // High-contrast black/white is independent of the dashboard color palette.
    const int16_t x = 16, y = 58, scale = 6, quiet = 4, size = 33;
    if (intersects(y, (size + quiet * 2) * scale))
      strip_.fillRect(x, y-stripY_, (size + quiet * 2)*scale, (size + quiet * 2)*scale, 0xffff);
    if (setupQrValid_) {
      for (int16_t row = 0; row < size; ++row) {
        const int16_t pixelY = y + (row + quiet)*scale;
        if (!intersects(pixelY, scale)) continue;
        for (int16_t col = 0; col < size; ++col)
          if (qrcodegen_getModule(setupQr_, col, row))
            strip_.fillRect(x+(col+quiet)*scale, pixelY-stripY_, scale, scale, 0x0000);
      }
    } else {
      label(60, 176, languageSet_ ? tr("QR недоступен", "QR unavailable") : "QR недоступен", 0x0000);
      label(36, 197, languageSet_ ? tr("Подключитесь вручную", "Connect manually") : "Connect manually", 0x0000);
    }
    label(278, 75, languageSet_ ? tr("Можно подключиться", "Manual setup") : "Вручную / Manual setup", Muted);
    if (languageSet_ && !english_) label(278, 92, "вручную:", Muted);
    label(278, 109, languageSet_ ? tr("Сеть Wi-Fi:", "Wi-Fi network") : "Сеть / Wi-Fi network", Muted);
    setupValue(129, setupSsid_, 2);
    label(278, 166, languageSet_ ? tr("Пароль:", "Password") : "Пароль / Password", Muted);
    setupValue(186, setupPassword_, 3);
    label(278, 244, languageSet_ ? tr("Затем откройте:", "Then open") : "Откройте / Open", Muted);
    char address[24];
    snprintf(address, sizeof(address), "http://%s", setupIp_);
    label(278, 264, address);
    label(278, 285, languageSet_ ? tr("Выберите домашний", "Select your home Wi-Fi") : "Выберите домашний Wi-Fi", Muted);
    label(278, 303, languageSet_ ? tr("Wi-Fi и сохраните", "and save the settings") : "Select your home Wi-Fi", Muted);
  }
#endif

  uint32_t stripeHash() const {
    const uint16_t *pixels = strip_.getBuffer();
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < unsigned(Width * StripHeight); ++i) {
      hash = (hash ^ uint8_t(pixels[i])) * 16777619u;
      hash = (hash ^ uint8_t(pixels[i] >> 8)) * 16777619u;
    }
    return hash;
  }

  bool intersects(int16_t y, int16_t h) const {
    return y < stripY_ + StripHeight && y + h > stripY_;
  }

  void card(int16_t x, int16_t y, int16_t w, int16_t h) {
    if (!intersects(y, h)) return;
    strip_.fillRoundRect(x, y-stripY_, w, h, 10, Card);
#if HT501_TFT_35
    strip_.drawRoundRect(x, y-stripY_, w, h, 10, Divider);
#endif
  }

  void line(int16_t x, int16_t y, int16_t h, uint16_t color) {
    if (intersects(y, h)) strip_.drawFastVLine(x, y-stripY_, h, color);
  }

  void label(int16_t x, int16_t baseline, const char *value, uint16_t color = Text,
#if HT501_TFT_35
             const uint8_t *font = u8g2_font_8x13_t_cyrillic, bool right = false) {
#else
             const uint8_t *font = u8g2_font_6x12_t_cyrillic, bool right = false) {
#endif
    text_.setFont(font);
    // U8g2_for_Adafruit_GFX resets transparency whenever the font changes.
    text_.setFontMode(1);
    const int16_t ascent = text_.getFontAscent(), descent = text_.getFontDescent();
    if (!intersects(baseline-ascent-1, ascent-descent+3)) return;
    if (right) x -= text_.getUTF8Width(value);
    text_.setForegroundColor(color);
    text_.drawUTF8(x, baseline-stripY_, value);
  }

#if HT501_TFT_35
  void boldNumber(int16_t x, int16_t baseline, const char *value, uint16_t color,
                  const uint8_t *font, bool right = false) {
    // A one-pixel horizontal expansion keeps the existing numeric typeface,
    // transparent background and vertical metrics, without another font asset.
    if (right) {
      text_.setFont(font);
      x -= text_.getUTF8Width(value) + 1;
    }
    label(x, baseline, value, color, font);
    label(x+1, baseline, value, color, font);
  }
#endif

  void renderReadings() {
#if HT501_TFT_35
    renderMainReadings();
#else
    char value[40], state[40];
    label(24, 22, tr("ВОЗДУХ", "AIR QUALITY"), Muted);
    label(256, 22, frame_.clock, Text, u8g2_font_6x12_t_cyrillic, true);

    card(8, 32, 154, 118);
    card(170, 32, 102, 54);
    card(170, 94, 102, 56);
    card(8, 154, 264, 62);
    const uint16_t co2Color = frame_.co2Usable ? Teal : Error;
    line(18, 43, 12, co2Color);
    label(26, 54, "CO2", Muted);
    if (frame_.co2Fresh) snprintf(value, sizeof(value), "%u", unsigned(frame_.co2Raw));
    else strlcpy(value, "---", sizeof(value));
    text_.setFont(u8g2_font_logisoso42_tn);
    const uint8_t *numberFont = text_.getUTF8Width(value) <= 132
      ? u8g2_font_logisoso42_tn : u8g2_font_logisoso24_tn;
    label(18, 111, value, co2Color, numberFont);
    if (frame_.co2Usable) strlcpy(state, "ppm", sizeof(state));
    else if (!frame_.co2StatusKnown) strlcpy(state, tr("RAW / статус?", "RAW / status unknown"), sizeof(state));
    else if (frame_.co2Error) snprintf(state, sizeof(state), "%sERR %04X",
                                      frame_.co2Fresh ? "RAW / " : "", unsigned(frame_.co2Error));
    else if (!frame_.co2Fresh) strlcpy(state, tr("Нет данных", "No data"), sizeof(state));
    else strlcpy(state, tr("RAW / вне диапазона", "RAW / out of range"), sizeof(state));
    label(20, 138, state, frame_.co2Usable ? Muted : Error);

    const bool climate = frame_.climateValid && isfinite(frame_.temperatureC) && isfinite(frame_.humidityRH);
    label(180, 48, tr("Температура", "Temperature"), Muted);
    if (climate) snprintf(value, sizeof(value), "%.1f", frame_.temperatureC);
    else strlcpy(value, "--.-", sizeof(value));
    label(180, 76, value, TemperatureColor, u8g2_font_logisoso18_tn);
    // The small Cyrillic subset has no degree glyph; draw it explicitly.
    strip_.drawCircle(252, 68-stripY_, 1, Muted);
    label(262, 75, "C", Muted, u8g2_font_6x12_t_cyrillic, true);
    label(180, 110, tr("Влажность", "Humidity"), Muted);
    if (climate) snprintf(value, sizeof(value), "%.1f", frame_.humidityRH);
    else strlcpy(value, "--.-", sizeof(value));
    label(180, 138, value, HumidityColor, u8g2_font_logisoso18_tn);
    label(262, 137, "%", Muted, u8g2_font_6x12_t_cyrillic, true);

    label(20, 170, frame_.pressureSeaLevel ? tr("Давление ~ ур. моря", "Pressure ~ sea level") : tr("Давление", "Pressure"), Muted);
    line(143, 178, 29, Divider);
    const bool pressure = frame_.pressureValid && isfinite(frame_.pressurePa);
    if (pressure) snprintf(value, sizeof(value), "%.1f", frame_.pressurePa/100.0f);
    else strlcpy(value, "--.-", sizeof(value));
    label(20, 192, value, Text, u8g2_font_logisoso18_tn);
    label(20, 207, tr("гПа", "hPa"), Muted);
    if (pressure) snprintf(value, sizeof(value), "%.1f", frame_.pressurePa/133.322387415f);
    else strlcpy(value, "--.-", sizeof(value));
    label(158, 192, value, Text, u8g2_font_logisoso18_tn);
    label(158, 207, tr("мм рт. ст.", "mmHg"), Muted);
    // The small panel has room for one weather line in the former status row.
    // Actual faults still take priority over an optional pressure tendency.
    if (frame_.co2Usable && climate && pressure) {
      const auto weather = pressure_weather::classify(frame_.pressureTrendValid ? frame_.pressureDelta3hHpa : NAN);
      text_.setFont(u8g2_font_6x12_t_cyrillic);
      const char *weatherText = pressure_weather::label(weather, english_);
      label((Width-text_.getUTF8Width(weatherText))/2, 225, weatherText, Muted, u8g2_font_6x12_t_cyrillic);
    } else {
      label(30, 225, frame_.co2Usable ? "S8: OK" : "S8: --", frame_.co2Usable ? Muted : Error);
      label(108, 225, climate ? "SHT: OK" : "SHT: --", climate ? Muted : Error);
      label(186, 225, pressure ? "BMP: OK" : "BMP: --", pressure ? Muted : Error);
    }
#endif
  }

#if HT501_TFT_35
#if HT501_TFT_COLOR_TEST
  static uint16_t diagnosticRgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t(r & 0xf8) << 8) | (uint16_t(g & 0xfc) << 3) | (b >> 3);
  }
  static uint16_t diagnosticColor(uint8_t page, uint8_t level) {
    const bool red = page == 1 || page == 4 || page == 5 || page == 7;
    const bool green = page == 2 || page == 4 || page == 6 || page == 7;
    const bool blue = page == 3 || page == 5 || page == 6 || page == 7;
    return diagnosticRgb(red ? level : 0, green ? level : 0, blue ? level : 0);
  }
  static uint16_t diagnosticSwatch(uint8_t index) {
    const uint16_t colors[] = {0xf800, 0x07e0, 0x001f, 0xffe0, 0xf81f, 0x07ff, 0xffff};
    return colors[index];
  }
  void testRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (intersects(y, h)) strip_.fillRect(x, y-stripY_, w, h, color);
  }
  void paintDirectTestRow() {
    const int16_t y0 = stripY_ > 118 ? stripY_ : 118;
    const int16_t y1 = stripY_ + StripHeight < 162 ? stripY_ + StripHeight : 162;
    if (y1 <= y0) return;
    for (uint8_t i = 0; i < 7; ++i)
      lcd_.fillRect(16 + i*64, y0, 60, y1-y0, diagnosticSwatch(i));
  }
  void renderColorTest() {
    strip_.fillScreen(0x0000);
    char header[88];
    const uint8_t levels[] = {0, 4, 8, 16, 32, 64, 128, 255};
    const char *names[] = {tr("ПАЛИТРА", "PALETTE"), tr("КРАСНЫЙ", "RED"), tr("ЗЕЛЕНЫЙ", "GREEN"),
      tr("СИНИЙ", "BLUE"), tr("ЖЕЛТЫЙ", "YELLOW"), tr("ПУРПУРНЫЙ", "MAGENTA"),
      tr("ГОЛУБОЙ", "CYAN"), tr("СЕРЫЙ", "GRAY")};
    snprintf(header, sizeof(header), tr("%s  |  ТЕСТ %u  %s / ИНВ %s", "%s  |  TEST %u  %s / INV %s"),
             names[colorPage_], unsigned(colorMode_), (colorMode_ & 1) ? "RGB" : "BGR",
             (colorMode_ & 2) ? tr("ВКЛ", "ON") : tr("ВЫКЛ", "OFF"));
    label(12, 20, header, 0xffff, u8g2_font_8x13_t_cyrillic);
    if (colorPage_ != 0) {
      label(16, 36, tr("0 = ЧЕРНЫЙ                        255 = МАКС", "0 = BLACK                         255 = FULL"),
            0xbdf7, u8g2_font_6x12_t_cyrillic);
      if (intersects(44, 176)) for (int16_t x = 0; x < 448; ++x)
        strip_.drawFastVLine(16+x, 44-stripY_, 176, diagnosticColor(colorPage_, uint32_t(x)*255/447));
      for (uint8_t i = 0; i < 8; ++i) {
        testRect(16+i*56, 242, 52, 40, diagnosticColor(colorPage_, levels[i]));
        char number[8];snprintf(number, sizeof(number), "%u", unsigned(levels[i]));
        label(18+i*56, 300, number, 0xffff, u8g2_font_6x12_t_cyrillic);
      }
      return;
    }
    const char *shortNames[] = {names[1], names[2], names[3], names[4], names[5], names[6], tr("БЕЛЫЙ", "WHITE")};
    label(16, 35, tr("БУФЕР", "BUFFER"), 0xbdf7, u8g2_font_6x12_t_cyrillic);
    label(16, 113, tr("НАПРЯМУЮ", "DIRECT"), 0xbdf7, u8g2_font_6x12_t_cyrillic);
    for (uint8_t i = 0; i < 7; ++i) {
      testRect(16+i*64, 44, 60, 44, diagnosticSwatch(i));
      testRect(16+i*64, 118, 60, 44, diagnosticSwatch(i));
      label(18+i*64, 100, shortNames[i], 0xffff, u8g2_font_6x12_t_cyrillic);
      label(18+i*64, 174, shortNames[i], 0xffff, u8g2_font_6x12_t_cyrillic);
    }
    label(16, 190, names[7], 0xbdf7, u8g2_font_6x12_t_cyrillic);
    for (uint8_t i = 0; i < 8; ++i) {
      testRect(16+i*56, 196, 52, 34, diagnosticColor(7, levels[i]));
      char number[8];snprintf(number, sizeof(number), "%u", unsigned(levels[i]));
      label(18+i*56, 242, number, 0xffff, u8g2_font_6x12_t_cyrillic);
    }
    for (uint8_t row = 0; row < 3; ++row) {
      const int16_t y = 254+row*18;
      if (!intersects(y, 14)) continue;
      for (int16_t x = 0; x < 448; ++x)
        strip_.drawFastVLine(16+x, y-stripY_, 14, diagnosticColor(row+1, uint32_t(x)*255/447));
    }
  }
#endif

  void renderGasReadings(bool compact) {
    const int16_t dividerY = compact ? 171 : 181;
    const int16_t baseline = compact ? 199 : 211;
    if (intersects(dividerY, 1)) strip_.drawFastHLine(28, dividerY-stripY_, 238, Divider);
    if (!frame_.gasPresent) {
      label(28, baseline, tr("SGP41: нет данных", "SGP41: no data"), Error);
      return;
    }
    if (frame_.gasWarming) {
      label(28, baseline, tr("SGP41: прогрев", "SGP41: warming up"), Muted);
      return;
    }
    if (!frame_.gasReady || !frame_.gasFresh) {
      label(28, baseline, tr("SGP41: нет данных", "SGP41: no data"), Error);
      return;
    }
    // VOC / NOx are unitless indices, not gas concentrations. An index of zero
    // means the algorithm has no result yet; never present it as clean air.
    char value[8];
    label(28, baseline, "VOC", Muted);
    if (frame_.vocValid && frame_.vocIndex >= 1 && frame_.vocIndex <= 500)
      snprintf(value, sizeof(value), "%u", unsigned(frame_.vocIndex));
    else strlcpy(value, "--", sizeof(value));
    boldNumber(67, baseline, value, Text, u8g2_font_logisoso18_tn);
    label(154, baseline, "NOx", Muted);
    if (frame_.noxValid && frame_.noxIndex >= 1 && frame_.noxIndex <= 500)
      snprintf(value, sizeof(value), "%u", unsigned(frame_.noxIndex));
    else strlcpy(value, "--", sizeof(value));
    boldNumber(193, baseline, value, Text, u8g2_font_logisoso18_tn);
  }

  void renderMainReadings() {
    char value[40], state[40];
    const bool climate = frame_.climateValid && isfinite(frame_.temperatureC) && isfinite(frame_.humidityRH);
    const bool pressure = frame_.pressureValid && isfinite(frame_.pressurePa);
    const bool light = frame_.illuminanceValid && isfinite(frame_.illuminanceLux) &&
                       frame_.illuminanceLux >= 0 && frame_.illuminanceLux <= 999999.0f;
    bool hintText = false;
    if (frame_.lightMessageActive) {
      for (unsigned i = 0; i < sizeof(frame_.lightMessage)-1 && frame_.lightMessage[i]; ++i)
        if (uint8_t(frame_.lightMessage[i]) > ' ') { hintText = true; break; }
    }
    const bool lightHint = light && hintText && frame_.co2Usable && climate && pressure;
    // Reserve the two-line footer only while it has visible content. This
    // decision is independent of the current stripe, so every card moves once.
    const bool compact = lightHint || !frame_.co2Usable || !climate || !pressure;
    const int16_t lowerTitle = compact ? 231 : 252;
    const int16_t lowerValue = compact ? 264 : 287;
    if (frame_.heightControlArmed) {
      snprintf(state, sizeof(state), tr("Яркость %u%%", "Brightness %u%%"), unsigned(frame_.displayBrightness > 100 ? 100 : frame_.displayBrightness));
      label(20, 27, state, Text, u8g2_font_8x13_t_cyrillic);
    } else if (frame_.distanceProbe) {
      if (frame_.distanceValid)
        snprintf(state, sizeof(state), tr("Дистанция: %u.%u см", "Distance: %u.%u cm"), unsigned(frame_.distanceMm / 10), unsigned(frame_.distanceMm % 10));
      else strlcpy(state, tr("Дистанция: нет данных", "Distance: no data"), sizeof(state));
      label(20, 27, state, Muted, u8g2_font_8x13_t_cyrillic);
    } else label(20, 27, tr("ВОЗДУХ", "AIR QUALITY"), Muted, u8g2_font_8x13_t_cyrillic);
    boldNumber(460, 33, frame_.clock, Text, u8g2_font_logisoso24_tn, true);
    card(12, 44, 270, compact ? 160 : 180);
    card(294, 44, 174, compact ? 74 : 84);
    card(294, compact ? 130 : 140, 174, compact ? 74 : 84);
    card(12, compact ? 216 : 236, 270, compact ? 70 : 76);
    card(294, compact ? 216 : 236, 174, compact ? 70 : 76);

    const uint16_t co2Color = frame_.co2Usable
      ? (co2_indicator::isHigh(frame_.co2Raw) ? Co2High : Co2Low) : Error;
    line(28, 58, 14, co2Color);
    label(40, 70, "CO2", Muted);
    if (frame_.co2Fresh) snprintf(value, sizeof(value), "%u", unsigned(frame_.co2Raw));
    else strlcpy(value, "---", sizeof(value));
    text_.setFont(u8g2_font_logisoso62_tn);
    const uint8_t *co2Font = text_.getUTF8Width(value) + 1 <= 238
      ? u8g2_font_logisoso62_tn : u8g2_font_logisoso42_tn;
    boldNumber(28, compact ? 143 : 151, value, co2Color, co2Font);
    if (frame_.co2Usable) strlcpy(state, "ppm", sizeof(state));
    else if (!frame_.co2StatusKnown) strlcpy(state, tr("RAW / статус?", "RAW / status unknown"), sizeof(state));
    else if (frame_.co2Error) snprintf(state, sizeof(state), "%sERR %04X",
                                      frame_.co2Fresh ? "RAW / " : "", unsigned(frame_.co2Error));
    else if (!frame_.co2Fresh) strlcpy(state, tr("Нет данных", "No data"), sizeof(state));
    else strlcpy(state, tr("RAW / вне диапазона", "RAW / out of range"), sizeof(state));
    label(28, compact ? 160 : 169, state, frame_.co2Usable ? Muted : Error);
    renderGasReadings(compact);

    label(310, 65, tr("Температура", "Temperature"), Muted);
    if (climate) snprintf(value, sizeof(value), "%.1f", frame_.temperatureC);
    else strlcpy(value, "--.-", sizeof(value));
    boldNumber(310, compact ? 105 : 113, value, TemperatureColor, u8g2_font_logisoso32_tn);
    strip_.drawCircle(440, (compact ? 93 : 101)-stripY_, 2, Muted);
    label(456, compact ? 104 : 112, "C", Muted, u8g2_font_8x13_t_cyrillic, true);
    label(310, compact ? 151 : 161, tr("Влажность", "Humidity"), Muted);
    if (climate) snprintf(value, sizeof(value), "%.1f", frame_.humidityRH);
    else strlcpy(value, "--.-", sizeof(value));
    boldNumber(310, compact ? 191 : 209, value, HumidityColor, u8g2_font_logisoso32_tn);
    label(456, compact ? 190 : 208, "%", Muted, u8g2_font_8x13_t_cyrillic, true);

    // '~' is the supported ASCII approximation mark in the bundled font.
    // The sea-level value is an estimate; the trend still uses station data.
    label(28, lowerTitle, frame_.pressureSeaLevel ? tr("Давл. ~ ур. моря", "Press. ~ sea level") : tr("Давление", "Pressure"), Muted,
          frame_.pressureSeaLevel ? u8g2_font_6x12_t_cyrillic : u8g2_font_8x13_t_cyrillic);
    if (pressure) snprintf(value, sizeof(value), "%.1f",
                           frame_.pressurePa / (frame_.pressureMmhg ? 133.322387415f : 100.0f));
    else strlcpy(value, "--.-", sizeof(value));
    boldNumber(28, lowerValue, value, Text, u8g2_font_logisoso26_tn);
    label(270, lowerValue-1, frame_.pressureMmhg ? tr("мм рт. ст.", "mmHg") : tr("гПа", "hPa"), Muted,
          u8g2_font_8x13_t_cyrillic, true);
    renderPressureTrend(pressure, lowerTitle, compact ? 279 : 306);

    label(310, lowerTitle, tr("Освещённость", "Illuminance"), Muted);
    if (!light) strlcpy(value, "--", sizeof(value));
    else snprintf(value, sizeof(value), frame_.illuminanceLux < 10.0f ? "%.1f" : "%.0f",
                  frame_.illuminanceLux);
    text_.setFont(u8g2_font_logisoso26_tn);
    const uint8_t *lightFont = text_.getUTF8Width(value) + 1 <= 122
      ? u8g2_font_logisoso26_tn : u8g2_font_logisoso18_tn;
    boldNumber(310, lowerValue, value, Text, lightFont);
    label(456, lowerValue-1, tr("лк", "lx"), Muted, u8g2_font_8x13_t_cyrillic, true);

    // Healthy sensors need no footer. Faults retain their labels, and stale
    // light never keeps an illumination hint on screen.
    if (lightHint && renderLightMessage()) return;
    if (!frame_.co2Usable) label(28, 309, "S8: --", Error);
    if (!climate) label(188, 309, "SHT: --", Error);
    if (!pressure) label(350, 309, "BMP: --", Error);
  }

  bool renderLightMessage() {
    if (!intersects(288, 32)) return true;
    // The existing 8x13 Cyrillic font is monospace. 56 glyphs occupy 448 px;
    // the validated 64-codepoint / 128-byte message therefore fits two lines.
    char clean[129]{}, lines[2][129]{};
    unsigned used = 0, characters = 0;
    const char *source = frame_.lightMessage;
    for (unsigned pos = 0, readChars = 0; source[pos] && readChars < 64; ++readChars) {
      const uint8_t lead = uint8_t(source[pos]);
      unsigned bytes = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 :
                       lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
      if (!bytes || pos + bytes > 128) break;
      bool complete = true;
      for (unsigned i = 1; i < bytes; ++i)
        if ((uint8_t(source[pos+i]) & 0xc0) != 0x80) complete = false;
      if (!complete) break; // Never pass an incomplete UTF-8 character to U8g2.
      const bool space = bytes == 1 && lead <= ' ';
      if (!space || (used && clean[used-1] != ' ')) {
        if (space) clean[used++] = ' ';
        else { memcpy(clean+used, source+pos, bytes); used += bytes; }
        ++characters;
      }
      pos += bytes;
    }
    if (used && clean[used-1] == ' ') { clean[--used] = 0; --characters; }
    if (!used) return false;
    unsigned start = 0;
    for (unsigned row = 0; row < 2 && clean[start]; ++row) {
      while (clean[start] == ' ') ++start;
      unsigned end = start, columns = 0, lastSpace = start, spaceColumn = 0;
      while (clean[end] && columns < 56) {
        if (clean[end] == ' ') { lastSpace = end; spaceColumn = columns; }
        ++end;
        while ((uint8_t(clean[end]) & 0xc0) == 0x80) ++end;
        ++columns;
      }
      // Prefer a word boundary unless it would leave more than one full line.
      if (clean[end] && lastSpace > start && characters - spaceColumn - 1 <= 56)
        end = lastSpace;
      memcpy(lines[row], clean+start, end-start);
      start = end;
    }
    label(12, lines[1][0] ? 301 : 309, lines[0], Text, u8g2_font_8x13_t_cyrillic);
    if (lines[1][0]) label(12, 316, lines[1], Text, u8g2_font_8x13_t_cyrillic);
    return true;
  }

  void renderPressureTrend(bool pressureFresh, int16_t titleBaseline, int16_t weatherBaseline) {
    if (!pressureFresh || !frame_.pressureTrendValid || !isfinite(frame_.pressureDelta3hHpa)) {
      label(28, weatherBaseline, pressureFresh ? pressure_weather::label(pressure_weather::Kind::Unknown, english_) :
            tr("Нет данных давления", "No pressure data"), Muted, u8g2_font_8x13_t_cyrillic);
      return;
    }
    const auto weather = pressure_weather::classify(frame_.pressureDelta3hHpa);
    label(28, weatherBaseline, pressure_weather::label(weather, english_), Muted, u8g2_font_8x13_t_cyrillic);
    const float delta = frame_.pressureDelta3hHpa /
      (frame_.pressureMmhg ? 1.33322387415f : 1.0f);
    // Round before choosing the arrow/sign so tiny changes never show '-0.0'.
    const long tenths = lroundf(delta * 10.0f);
    const int direction = tenths > 0 ? 1 : (tenths < 0 ? -1 : 0);
    const unsigned long magnitude = tenths < 0 ? static_cast<unsigned long>(-tenths)
                                             : static_cast<unsigned long>(tenths);
    char text[48];
    if (frame_.pressureSeaLevel)
      snprintf(text, sizeof(text), tr("у прибора %s%lu,%lu / 3ч", "Local %s%lu.%lu / 3h"), direction > 0 ? "+" :
               (direction < 0 ? "-" : ""), magnitude / 10, magnitude % 10);
    else
      snprintf(text, sizeof(text), tr("%s%lu,%lu %s / 3ч", "%s%lu.%lu %s / 3h"), direction > 0 ? "+" :
               (direction < 0 ? "-" : ""), magnitude / 10, magnitude % 10,
               frame_.pressureMmhg ? tr("мм", "mmHg") : tr("гПа", "hPa"));
    text_.setFont(u8g2_font_6x12_t_cyrillic);
    const int16_t textX = 270-text_.getUTF8Width(text);
    // Draw the arrow explicitly: the compact Cyrillic font has no arrow glyphs.
    const int16_t x = textX-10, top = titleBaseline-9, bottom = titleBaseline-1;
    if (direction) {
      strip_.drawFastVLine(x, top-stripY_, bottom-top+1, Muted);
      const int16_t tip = direction > 0 ? top : bottom;
      const int16_t shoulder = tip + (direction > 0 ? 3 : -3);
      strip_.drawLine(x, tip-stripY_, x-3, shoulder-stripY_, Muted);
      strip_.drawLine(x, tip-stripY_, x+3, shoulder-stripY_, Muted);
    } else {
      strip_.drawFastHLine(x-3, titleBaseline-5-stripY_, 7, Muted);
    }
    label(textX, titleBaseline, text, Muted, u8g2_font_6x12_t_cyrillic);
  }
#endif

  void renderCalibration() {
#if HT501_TFT_35
    label(20, 27, "S8", Muted, u8g2_font_8x13_t_cyrillic);
    card(12, 64, 456, 174);
    label(36, 105, tr("Калибровка S8", "S8 calibration"), TemperatureColor, u8g2_font_8x13_t_cyrillic);
    label(36, 151, "bCAL / 400 ppm", Text, u8g2_font_8x13_t_cyrillic);
    label(36, 194, tr("Свежий воздух", "Fresh air"), Muted);
    label(20, 279, tr("Ожидаем ответ датчика", "Waiting for the sensor"), Muted);
#else
    label(24, 22, "S8", Muted);
    card(8, 64, 264, 120);
    label(32, 100, tr("Калибровка S8", "S8 calibration"), TemperatureColor);
    label(32, 128, "bCAL / 400 ppm", Text);
    label(32, 156, tr("Свежий воздух", "Fresh air"), Muted);
    label(16, 218, tr("Ожидаем ответ датчика", "Waiting for the sensor"), Muted);
#endif
  }
};
