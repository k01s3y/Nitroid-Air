#pragma once

// The sensor loop owns all UART/I2C/display access. MQTT has its own worker.
// HTTP and storage never take locks used by that loop for longer than a POD copy.
#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <esp_http_server.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <sys/time.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include "NetworkSetup.h"
#include "UiLanguage.h"
#include "MqttService.h"
#include <math.h>
#include <algorithm>
#include <new>
#include "HistoryStore.h"
#include "HistoryBucket.h"
#include "HistoryLightWindow.h"
#include "LightRules.h"
#include "PressureWeather.h"
#include "PressureReference.h"
#include "WebAsset.h"
#if NITROID_OTA
#include <memory>
#include "AirOta.h"
#endif

namespace monitor {

struct Sample {
  uint16_t co2Raw = 0, co2Error = 0xffff;
  bool co2Valid = false;
  uint32_t co2Age = UINT32_MAX;
  float temperature = 0, humidity = 0, pressurePa = 0;
  bool temperatureValid = false, humidityValid = false, pressureValid = false;
  uint32_t temperatureAge = UINT32_MAX, humidityAge = UINT32_MAX, pressureAge = UINT32_MAX;
  uint16_t vocIndex=0, noxIndex=0;
  float illuminanceLux=0;
  bool vocValid=false, noxValid=false, illuminanceValid=false;
};
struct DisplayState {
  ui_language::Choice language = ui_language::Choice::Unset;
  pressure_reference::Config pressure{};
  bool on = true;
  uint8_t brightness = 38;  // Saved manual level; automatic control never overwrites it.
  uint8_t autoMinBrightness = 1;
  uint8_t distanceMode = 3;
  bool pressureMmhg = false, autoBrightness = true, gestureScreen = true, gestureBrightness = false;
  uint32_t revision = 1; // Runtime fence for external settings; never persisted.
};
struct BoardLightState {
  bool on = false;
  uint8_t brightness = 15;
  uint8_t mode = 0; // 0: selected manual color, 1: valid CO2 green/red.
  uint32_t color = 0x2080FF;
};
// Diagnostic live data only: keep the existing history file format unchanged.
struct OpticalState {
  bool lightPresent = false, lightValid = false, gesturePresent = false, gestureReady = false;
  float lux = 0;
  uint16_t lightRaw = 0;
  uint8_t gestureId = 0;
  uint32_t lightErrors = 0, gestureErrors = 0, gestureCount = 0;
  uint32_t fifoOverflows = 0, sessionTimeouts = 0;
  uint32_t heightGestureCount = 0;
  bool heightArmed = false;
  char lastHeightGesture[8]{};
  char lightStatus[32]{}, gestureStatus[32]{}, lastGesture[12]{};
  bool distancePresent = false, distanceReady = false, distanceValid = false, distanceRunning = false;
  uint16_t distanceMm = 0;
  uint8_t rangeStatus = 255;
  uint32_t distanceErrors = 0, distanceTimeouts = 0, distanceCount = 0, distanceLastGoodMs = 0;
  char distanceStatus[32]{};
};
struct NetworkState {
  bool connected = false, apActive = false, setupVisible = false;
  char hostname[64]{};
  int rssi = 0;
  char ssid[33]{}, ip[16]{}, setupSsid[24]{}, setupPassword[17]{}, setupIp[16]{};
};

struct GasState {
  bool present=false, ready=false, vocValid=false, noxValid=false, compensated=false;
  uint16_t vocIndex=0, noxIndex=0, rawVoc=0, rawNox=0;
  uint32_t lastGoodMs=0, okCount=0, ioErrors=0, crcErrors=0;
  char status[32]{};
};

class MonitorService {
 public:
#if NITROID_OTA
  air_ota::View otaView(){return ota_.view();}
  void serviceOta(bool displayReady){ota_.service(displayReady && worker_ && server_ && storageReady_ && otaRoutes_);}
#endif
  bool begin() {
    sampleQueue_ = xQueueCreate(16, sizeof(Packet));
    commandQueue_ = xQueueCreate(4, sizeof(Command));
    historyMutex_ = xSemaphoreCreateMutex();
    if (!sampleQueue_ || !commandQueue_ || !historyMutex_) return false;
    snprintf(id_, sizeof(id_), "%06lX", (unsigned long)(ESP.getEfuseMac() & 0xffffff));
    session_ = esp_random();
    for (unsigned i = 0; i < 4; ++i) snprintf(csrf_ + i * 8, 9, "%08lx", (unsigned long)esp_random());
    Preferences p;
    if (p.begin("monitor", false)) {
      const auto savedDisplay=loadDisplayConfig(p);
      display_.distanceMode=savedDisplay.mode;display_.brightness=savedDisplay.brightness;display_.autoMinBrightness=savedDisplay.autoMinBrightness;deriveDisplayMode(display_);
      display_.on = p.getBool("screen", true);
      display_.pressureMmhg = p.getBool("pressure_mmhg", false);
      pressure_reference::Config savedPressure;
      if (p.getBytesLength("pressure_cfg") == sizeof(savedPressure) &&
          p.getBytes("pressure_cfg", &savedPressure, sizeof(savedPressure)) == sizeof(savedPressure) &&
          pressure_reference::valid(savedPressure)) display_.pressure = savedPressure;
      boardLight_ = boardLightFromConfig(loadBoardLightConfig(p));
      light_rules::Config savedRules;
      if (p.getBytesLength("light_rules") == sizeof(savedRules) &&
          p.getBytes("light_rules", &savedRules, sizeof(savedRules)) == sizeof(savedRules) &&
          light_rules::validConfig(savedRules)) lightRules_ = savedRules;
      offsetMin_ = p.getShort("utc_offset", 240);
      p.getString("name", name_, sizeof(name_));
      p.getString("hostname", hostname_, sizeof(hostname_));
      p.getString("ssid", homeSsid_, sizeof(homeSsid_));
      p.getString("password", homePassword_, sizeof(homePassword_));
      // New credentials are one NVS value, so an interrupted update cannot
      // combine a new SSID with the previous network's password.
      WifiCredentials saved{};
      if (p.getBytesLength("wifi_cfg") == sizeof(saved) &&
          p.getBytes("wifi_cfg", &saved, sizeof(saved)) == sizeof(saved) &&
          validWifiCredentials(saved.ssid, saved.password)) {
        strlcpy(homeSsid_, saved.ssid, sizeof(homeSsid_));
        strlcpy(homePassword_, saved.password, sizeof(homePassword_));
      }
      wipe(saved.password, sizeof(saved.password));
      display_.language = ui_language::initial(p.getUChar("language", 0), homeSsid_[0] != 0);
      p.getString("ap_pass", network_.setupPassword, sizeof(network_.setupPassword));
      trendResetEpoch_ = p.getUInt("trend_reset", 0);
      if (strlen(network_.setupPassword) < 8) {
        const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        for (unsigned i = 0; i < 12; ++i) network_.setupPassword[i] = alphabet[esp_random() % (sizeof(alphabet)-1)];
        network_.setupPassword[12] = 0;
        p.putString("ap_pass", network_.setupPassword);
      }
      p.end();
    }
    effectiveBrightness_ = display_.on ? display_.brightness : 0;
    if (!name_[0]) strlcpy(name_, "Nitroid Air", sizeof(name_));
    char normalized[64];
    if (!network_setup::normalizeHostname(hostname_,normalized,sizeof(normalized))) {
      if (homeSsid_[0]) strlcpy(hostname_,"nitroid-air",sizeof(hostname_));
      else snprintf(hostname_,sizeof(hostname_),"nitroid-air-%s",id_);
      network_setup::normalizeHostname(hostname_,normalized,sizeof(normalized));
    }
    strlcpy(hostname_,normalized,sizeof(hostname_));
    if(p.begin("monitor",false)){p.putString("hostname",hostname_);p.end();}
    strlcpy(network_.hostname,hostname_,sizeof(network_.hostname));
    snprintf(network_.setupSsid, sizeof(network_.setupSsid), "Nitroid-Air-%s", id_);
    strlcpy(network_.setupIp, "192.168.4.1", sizeof(network_.setupIp));
    if (strlen(network_.setupPassword) < 8) { // NVS failure still permits a temporary setup AP.
      snprintf(network_.setupPassword, sizeof(network_.setupPassword), "%08lx%04lx",
               (unsigned long)esp_random(), (unsigned long)(esp_random() & 0xffff));
    }
    storageReady_ = mountHistory();
    if (storageReady_) storageReady_ = history_.begin(LittleFS);
    if (!storageReady_ && !storageError_[0]) strlcpy(storageError_, history_.error(), sizeof(storageError_));
    refreshHistoryStats();
    // Arduino initializes esp_netif/lwIP as part of starting Wi-Fi. Do this
    // before httpd creates its TCP sockets (otherwise tcpip mailbox is absent).
    WiFi.persistent(false);
    WiFi.setHostname(hostname_);
    WiFi.mode(WIFI_STA);
    if(!WiFi.STA.setHostname(hostname_))Serial0.println("NETWORK hostname_apply_failed=1");
    WiFi.setAutoReconnect(true);
    WiFi.setMinSecurity(WIFI_AUTH_OPEN);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 10240;
    config.task_priority = 1; // C3 has one core; never starve UART servicing.
    config.max_uri_handlers = 26;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    if (httpd_start(&server_, &config) != ESP_OK) return false;
    addRoute("/", HTTP_GET, rootHandler);
    addRoute("/api/status", HTTP_GET, statusHandler);
    addRoute("/api/optics", HTTP_GET, opticsHandler);
    addRoute("/api/board-light", HTTP_GET, boardLightHandler);
    addRoute("/api/board-light", HTTP_POST, boardLightHandler);
    addRoute("/api/settings", HTTP_GET, settingsHandler);
    addRoute("/api/settings", HTTP_POST, settingsHandler);
    addRoute("/api/language", HTTP_POST, languageHandler);
    addRoute("/api/mqtt", HTTP_GET, mqttHandler);
    addRoute("/api/mqtt", HTTP_POST, mqttHandler);
    addRoute("/api/light-rules", HTTP_GET, lightRulesHandler);
    addRoute("/api/light-rules", HTTP_POST, lightRulesHandler);
    addRoute("/api/history", HTTP_GET, historyHandler);
    addRoute("/api/export.csv", HTTP_GET, csvHandler);
    addRoute("/api/time", HTTP_POST, timeHandler);
    addRoute("/api/wifi/scan", HTTP_GET, scanHandler);
    addRoute("/api/wifi", HTTP_POST, wifiHandler);
    addRoute("/api/trend/reset", HTTP_POST, resetTrendHandler);
    addRoute("/api/wifi/setup", HTTP_POST, setupHandler);
#if NITROID_OTA
    otaBoot_=esp_random();
    otaRoutes_=addRoute("/api/ota",HTTP_GET,otaHandler) &&
      addRoute("/api/ota/code",HTTP_POST,otaHandler) &&
      addRoute("/api/ota",HTTP_POST,otaHandler);
#endif
    addRoute("/*", HTTP_GET, captiveHandler);
    if(!mqtt_.begin(id_,mqttPayload,this))Serial0.println("MQTT worker_start_failed=1");
    return xTaskCreate(workerEntry, "monitor-store", 6144, this, 1, &worker_) == pdPASS;
  }

  void publish(const Sample &sample) {
    Packet packet{};
    packet.sample = sample;
    packet.uptime = uptime();
    packet.epoch = epoch();
    portENTER_CRITICAL(&stateMux_);
    latest_ = sample;
    latestUptime_ = packet.uptime;
    portEXIT_CRITICAL(&stateMux_);
    if (sampleQueue_ && xQueueSend(sampleQueue_, &packet, 0) != pdTRUE) {
      portENTER_CRITICAL(&stateMux_); ++dropped_; portEXIT_CRITICAL(&stateMux_);
    }
  }
  DisplayState displayState() const {
    portENTER_CRITICAL(&stateMux_); DisplayState d = display_; portEXIT_CRITICAL(&stateMux_); return d;
  }
  BoardLightState boardLightState() const {
    portENTER_CRITICAL(&stateMux_); auto light=boardLight_; portEXIT_CRITICAL(&stateMux_); return light;
  }
  // Distance gestures may commit only against the settings used to arm them.
  // Return true for an accepted request, including an unchanged manual level.
  bool setBrightnessFromDistance(uint8_t absolute, uint32_t expectedRevision) {
    bool accepted=false;
    portENTER_CRITICAL(&stateMux_);
    if(display_.revision==expectedRevision&&display_.distanceMode==4&&display_.on&&display_.gestureBrightness&&
       displayBrightnessAvailable_&&absolute>=1&&absolute<=100) {
      display_.brightness=absolute;accepted=true;
    }
    portEXIT_CRITICAL(&stateMux_);return accepted;
  }
  bool toggleScreenFromDistance(uint32_t expectedRevision) {
    bool accepted=false;
    portENTER_CRITICAL(&stateMux_);
    if(display_.revision==expectedRevision&&display_.gestureScreen) {
      display_.on=!display_.on;accepted=true;
    }
    portEXIT_CRITICAL(&stateMux_);return accepted;
  }
  // Sensor-loop entry points: bounded POD updates only, never flash/storage.
  void toggleScreenFromGesture() {
    portENTER_CRITICAL(&stateMux_);
    if (display_.gestureScreen) display_.on = !display_.on;
    portEXIT_CRITICAL(&stateMux_);
  }
  bool adjustBrightnessFromGesture(int8_t delta, uint8_t currentEffective) {
    bool changed=false;
    portENTER_CRITICAL(&stateMux_);
    if(display_.distanceMode==4&&display_.on&&display_.gestureBrightness&&displayAutoAvailable_) {
      const int base=display_.autoBrightness?currentEffective:display_.brightness;
      const uint8_t next=uint8_t(constrain(base+int(delta),1,100));
      changed=display_.autoBrightness||display_.brightness!=next;
      display_.brightness=next;display_.autoBrightness=false;
    }
    portEXIT_CRITICAL(&stateMux_);
    return changed;
  }
  void publishDisplayRuntime(uint8_t effectiveBrightness, bool autoActive) {
    const uint32_t now = uptime();
    portENTER_CRITICAL(&stateMux_);
    effectiveBrightness_ = display_.on ? uint8_t(constrain(effectiveBrightness, 1, 100)) : uint8_t(0);
    autoActive_ = autoActive && display_.on && display_.autoBrightness && displayAutoAvailable_;
    displayRuntimePublished_ = now;
    portEXIT_CRITICAL(&stateMux_);
  }
  light_rules::Config lightRulesConfig() const {
    portENTER_CRITICAL(&stateMux_); auto c=lightRules_; portEXIT_CRITICAL(&stateMux_); return c;
  }
  light_rules::Snapshot lightAlertSnapshot() const {
    const uint32_t now=millis();
    portENTER_CRITICAL(&stateMux_); auto result=lightAlerts_; portEXIT_CRITICAL(&stateMux_);
    if(uint32_t(now-result.updatedMs)>5000) {
      result.lightValid=false;result.activeMask=result.activeCount=0;
      result.firstRule=255;result.firstText[0]=0;
    }
    return result;
  }
  // Called only by the sensor loop. Config changes invalidate pending holds;
  // HTTP may replace the config while computation runs outside the short lock.
  void evaluateLightRules(uint32_t nowMs, bool valid, float lux) {
    light_rules::Config config;uint32_t revision;
    portENTER_CRITICAL(&stateMux_);config=lightRules_;revision=lightRulesRevision_;portEXIT_CRITICAL(&stateMux_);
    if(revision!=evaluatedLightRulesRevision_) {lightEvaluator_.reset();evaluatedLightRulesRevision_=revision;}
    const auto result=lightEvaluator_.evaluate(config,nowMs,valid,lux);
    portENTER_CRITICAL(&stateMux_);if(revision==lightRulesRevision_)lightAlerts_=result;portEXIT_CRITICAL(&stateMux_);
  }
  // Read the worker's cached result only. Never visit history from the sensor loop.
  bool pressureTrend3h(float &deltaHpa) const {
    Trend t; Sample sample; uint32_t published; bool historyOk;
    portENTER_CRITICAL(&stateMux_);
    t = trend_; sample = latest_; published = latestUptime_;
    historyOk = storageReady_ && !storageError_[0];
    portEXIT_CRITICAL(&stateMux_);
    deltaHpa = NAN;
    if (!isfinite(t.delta[0]) || !pressure_weather::cacheUsable(historyOk,
        t.historyReadOk, uptime(), epoch(), t.computedUptime, t.computedEpoch,
        sample.pressureValid, published, sample.pressureAge)) return false;
    deltaHpa = t.delta[0];
    return true;
  }
  void publishOptics(const OpticalState &state) {
    const uint32_t now = uptime(), nowMs = millis();
    portENTER_CRITICAL(&stateMux_);
    optics_ = state;
    opticsPublished_ = now;
    opticsPublishedMs_ = nowMs;
    portEXIT_CRITICAL(&stateMux_);
  }
  void publishGas(const GasState &state) {
    const uint32_t now=millis();
    portENTER_CRITICAL(&stateMux_);
    gas_=state;
    gas_.status[sizeof(gas_.status)-1]=0;
    gasPublishedMs_=now;
    portEXIT_CRITICAL(&stateMux_);
  }
  // Set once before begin() starts the HTTP service.
  void setDisplayBrightnessAvailable(bool available) { displayBrightnessAvailable_ = available; }
  void setDisplayAutoAvailable(bool available) { displayAutoAvailable_ = available; }
  void setBoardLightAvailable(bool available) { boardLightAvailable_ = available; }
  bool formatClock(char *text, size_t capacity) const {
    if (!text || capacity < 6) return false;
    const uint32_t utc = epoch();
    if (!utc) { strlcpy(text, "--:--", capacity); return false; }
    portENTER_CRITICAL(&stateMux_);
    const int16_t offset = offsetMin_;
    portEXIT_CRITICAL(&stateMux_);
    // Same timezone as the web page; never block waiting for network time.
    const uint32_t daySeconds = uint32_t((int64_t(utc) + int64_t(offset) * 60) % 86400);
    snprintf(text, capacity, "%02u:%02u", unsigned(daySeconds / 3600), unsigned(daySeconds / 60 % 60));
    return true;
  }
  NetworkState networkState() const {
    portENTER_CRITICAL(&stateMux_); NetworkState n = network_; portEXIT_CRITICAL(&stateMux_); return n;
  }
  uint32_t droppedSamples() const {
    portENTER_CRITICAL(&stateMux_); uint32_t d = dropped_; portEXIT_CRITICAL(&stateMux_); return d;
  }
  bool requestSetup(bool close=false) { Command c{}; c.kind = close?Command::CloseSetup:Command::Setup; return commandQueue_ && xQueueSend(commandQueue_, &c, 0)==pdTRUE; }
  // Physical USB console and HTTP provisioning share this bounded queue.
  // true means accepted for processing; WIFI_CONFIG_SAVED confirms persistence.
  bool configureWifi(const char *ssid, const char *password) {
    if (!commandQueue_ || !validWifiCredentials(ssid, password)) return false;
    Command c{}; c.kind = Command::Wifi;
    strlcpy(c.ssid, ssid, sizeof(c.ssid));
    strlcpy(c.password, password, sizeof(c.password));
    bool accepted = xQueueSend(commandQueue_, &c, 0) == pdTRUE;
    wipe(c.password, sizeof(c.password));
    return accepted;
  }

 private:
  struct WifiCredentials { char ssid[33]{}; char password[65]{}; };
  struct Packet { Sample sample; uint32_t uptime, epoch; };
  struct Command {
    enum Kind : uint8_t { Setup, Wifi, Scan, ResetTrend, CloseSetup } kind;
    char ssid[33]{}, password[65]{};
  };
  struct HistoryStats { size_t count=0, pending=0, unsynced=0, bytes=0; };
  struct Trend {
    float delta[3] = {NAN,NAN,NAN}; uint32_t resetEpoch=0;
    uint32_t computedEpoch=0, computedUptime=0;
    bool historyReadOk=false;
  };
  struct Aggregate {
    bool active=false, timeConsistent=true;
    uint32_t minute=0, firstEpoch=0, firstUptime=0, lastUptime=0, session=0;
    double sum[7]{};
    uint16_t count[7]{};
  } aggregate_;
  HistoryLightWindow historyLight_;
  struct ScanRow { char ssid[33]{}; int rssi=0; bool secure=true; };
  template<size_t N> struct FormFields {
    String key[N], value[N]; unsigned count=0;
    bool get(const char *k, String &v) const { for (unsigned i=0;i<count;++i) if(key[i]==k){v=value[i];return true;} return false; }
  };
  using Form = FormFields<12>;
  struct DisplayConfig { uint8_t version=2, mode=3, brightness=38, autoMinBrightness=1; };
  static_assert(sizeof(DisplayConfig)==4, "Display config storage layout");
  // Fixed-width bytes avoid loading invalid bool representations from NVS.
  struct BoardLightConfig {
    uint8_t version=2, on=0, brightness=15, mode=0;
    uint32_t color=0x2080FF;
  };
  static_assert(sizeof(BoardLightConfig)==8, "Board light storage layout");
  mutable portMUX_TYPE stateMux_ = portMUX_INITIALIZER_UNLOCKED;
  QueueHandle_t sampleQueue_ = nullptr, commandQueue_ = nullptr;
  SemaphoreHandle_t historyMutex_ = nullptr;
  TaskHandle_t worker_ = nullptr;
  httpd_handle_t server_ = nullptr;
#if NITROID_OTA
  air_ota::Update ota_;
  uint32_t otaBoot_=0;
  bool otaRoutes_=false;
#endif
  HistoryStore history_;
  air_mqtt::Service mqtt_;
  Sample latest_;
  DisplayState display_;
  BoardLightState boardLight_;
  bool boardLightAvailable_ = false;
  OpticalState optics_;
  uint32_t opticsPublished_ = 0, opticsPublishedMs_ = 0;
  GasState gas_;
  uint32_t gasPublishedMs_=0;
  bool displayBrightnessAvailable_ = true;
  bool displayAutoAvailable_ = false, autoActive_ = false;
  uint8_t effectiveBrightness_ = 38;
  uint32_t displayRuntimePublished_ = 0;
  light_rules::Config lightRules_;
  light_rules::Snapshot lightAlerts_;
  light_rules::Evaluator lightEvaluator_; // Sensor-loop owner only.
  uint32_t lightRulesRevision_=1, evaluatedLightRulesRevision_=0;
  NetworkState network_;
  HistoryStats historyStats_;
  Trend trend_;
  ScanRow scanRows_[20];
  unsigned scanCount_=0;
  bool scanning_=false, storageReady_=false;
  char storageError_[96]{}, name_[33]{}, homeSsid_[33]{}, homePassword_[65]{}, id_[7]{}, csrf_[33]{}, hostname_[64]{};
  uint32_t networkRestartAt_=0, manualSetupUntil_=0, lastMdnsTry_=0;
  bool mdnsRunning_=false;
  int setupDnsSocket_=-1;
  int16_t offsetMin_=240;
  uint32_t latestUptime_=0, dropped_=0, session_=0, trendResetEpoch_=0;
  uint32_t lastPacketEpoch_=0,lastPacketUptime_=0,lastRetry_=0,disconnectedSince_=0,connectedSince_=0,lastHealth_=0;
  uint32_t lastTrendMs_=0, lastScan_=0;
  bool networkStarted_=false, connectedBefore_=false, ntpStarted_=false;

  static uint32_t uptime() { return uint32_t(esp_timer_get_time() / 1000000ULL); }
  static uint32_t epoch() { time_t t=time(nullptr); return t>=1704067200LL && t<4102444800LL ? uint32_t(t) : 0; }
  static String quote(const char *s) {
    String out="\"";
    for (const uint8_t *p=(const uint8_t*)s; *p; ++p) {
      if (*p=='"' || *p=='\\') {out+='\\';out+=char(*p);}
      else if (*p<32) {char b[7];snprintf(b,sizeof(b),"\\u%04x",*p);out+=b;}
      else out+=char(*p);
    }
    out+='"'; return out;
  }
  static String num(float v, bool valid, unsigned decimals=2) { return valid && isfinite(v) ? String(v,decimals) : String("null"); }
  static bool unsignedNumber(const String &s, uint32_t &out) {
    if (!s.length() || s.length()>10) return false;
    uint64_t value=0; for(unsigned i=0;i<s.length();++i){if(s[i]<'0'||s[i]>'9')return false;value=value*10+s[i]-'0';if(value>UINT32_MAX)return false;} out=value;return true;
  }
  static void deriveDisplayMode(DisplayState &d) {
    d.autoBrightness=d.distanceMode!=4;
    d.gestureScreen=d.distanceMode>=3;
    d.gestureBrightness=d.distanceMode==4;
  }
  static bool validDisplayConfig(const DisplayConfig &c) {
    return c.mode>=1&&c.mode<=4&&c.brightness>=1&&c.brightness<=100&&
      ((c.version==1&&c.autoMinBrightness==0)||(c.version==2&&c.autoMinBrightness>=1&&c.autoMinBrightness<=100));
  }
  static DisplayConfig loadDisplayConfig(Preferences &p) {
    DisplayConfig c;
    if(p.isKey("display_cfg")) {
      if(p.getBytesLength("display_cfg")!=sizeof(c)||p.getBytes("display_cfg",&c,sizeof(c))!=sizeof(c)||!validDisplayConfig(c))return DisplayConfig{};
      if(c.version==1){c.version=2;c.autoMinBrightness=1;}
    } else {
      c.brightness=uint8_t(constrain(p.getUChar("brightness",38),1,100));
      c.mode=p.getBool("gesture_bright",true)&&!p.getBool("auto_brightness",true)?4:p.getBool("gesture_screen",true)?3:2;
    }
    return c;
  }
  static bool validBoardLightConfig(const BoardLightConfig &c) {
    return ((c.version==1&&c.mode==0)||(c.version==2&&c.mode<=1)) &&
      c.on<=1 && c.brightness>=1 && c.brightness<=100 && c.color<=0xffffff;
  }
  static BoardLightState boardLightFromConfig(const BoardLightConfig &c) {
    BoardLightState light;light.on=c.on;light.brightness=c.brightness;light.color=c.color;light.mode=c.mode;return light;
  }
  static BoardLightConfig loadBoardLightConfig(Preferences &p) {
    BoardLightConfig c;
    if(p.getBytesLength("board_light")!=sizeof(c)||
       p.getBytes("board_light",&c,sizeof(c))!=sizeof(c)||!validBoardLightConfig(c))return BoardLightConfig{};
    return c;
  }
  static bool rgbHex(const String &text, uint32_t &color) {
    if(text.length()!=6)return false;
    uint32_t parsed=0;
    for(unsigned i=0;i<6;++i) {
      const char c=text[i];unsigned digit;
      if(c>='0'&&c<='9')digit=c-'0';else if(c>='a'&&c<='f')digit=c-'a'+10;
      else if(c>='A'&&c<='F')digit=c-'A'+10;else return false;
      parsed=(parsed<<4)|digit;
    }
    color=parsed;return true;
  }
  static bool decode(const String &in, String &out) {
    out="";
    auto hex=[](char c)->int {if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;};
    for(unsigned i=0;i<in.length();++i){char c=in[i];if(c=='+')c=' ';else if(c=='%'){if(i+2>=in.length())return false;int a=hex(in[++i]),b=hex(in[++i]);if(a<0||b<0)return false;c=char(a*16+b);}if(c==0)return false;out+=c;}return true;
  }
  template<size_t N> static bool parseForm(const String &body,FormFields<N> &f) {
    unsigned pos=0;
    while(pos<body.length()) {
      if(f.count>=N)return false;
      int end=body.indexOf('&',pos);if(end<0)end=body.length();
      int eq=body.indexOf('=',pos);if(eq<0||eq>end)return false;
      if(!decode(body.substring(pos,eq),f.key[f.count])||!decode(body.substring(eq+1,end),f.value[f.count]))return false;
      for(unsigned i=0;i<f.count;++i)if(f.key[i]==f.key[f.count])return false;
      ++f.count;pos=end+1;
    } return true;
  }
  static bool cleanText(const String &s) {for(unsigned i=0;i<s.length();++i)if((uint8_t)s[i]<32 || (uint8_t)s[i]==127)return false;return true;}
  static void wipe(void *memory, size_t size) {
    volatile uint8_t *p = static_cast<volatile uint8_t *>(memory);
    while (size--) *p++ = 0;
  }
  static bool validWifiCredentials(const char *ssid, const char *password) {
    if (!ssid || !password) return false;
    const size_t nameLength = strnlen(ssid, 33), passwordLength = strnlen(password, 65);
    if (!nameLength || nameLength > 32 || passwordLength > 63 ||
        (passwordLength && passwordLength < 8)) return false;
    for (size_t i = 0; i < nameLength; ++i)
      if (uint8_t(ssid[i]) < 32 || uint8_t(ssid[i]) == 127) return false;
    for (size_t i = 0; i < passwordLength; ++i)
      if (uint8_t(password[i]) < 32 || uint8_t(password[i]) == 127) return false;
    return true;
  }
  static MonitorService &self(httpd_req_t *r) {return *static_cast<MonitorService*>(r->user_ctx);}
  bool addRoute(const char *path,httpd_method_t method,esp_err_t (*fn)(httpd_req_t*)) {
    httpd_uri_t route{};route.uri=path;route.method=method;route.handler=fn;route.user_ctx=this;return httpd_register_uri_handler(server_,&route)==ESP_OK;
  }
  static String header(httpd_req_t *r,const char *key,size_t maxLength=128) {
    size_t len=httpd_req_get_hdr_value_len(r,key);if(!len||len>maxLength)return String();
    String result;result.reserve(len+1);char b[192];if(len>=sizeof(b))return String();
    if(httpd_req_get_hdr_value_str(r,key,b,sizeof(b))!=ESP_OK)return String();return String(b);
  }
  static void commonHeaders(httpd_req_t *r) {
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Content-Type-Options","nosniff");
    httpd_resp_set_hdr(r,"Referrer-Policy","no-referrer");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
  }
  static esp_err_t json(httpd_req_t *r,const String &body,const char *status="200 OK") {
    commonHeaders(r);httpd_resp_set_status(r,status);httpd_resp_set_type(r,"application/json; charset=utf-8");return httpd_resp_send(r,body.c_str(),body.length());
  }
  static esp_err_t fail(httpd_req_t *r,const char *message,const char *status="400 Bad Request") {return json(r,String("{\"ok\":false,\"error\":")+quote(message)+"}",status);}
  bool allowed(httpd_req_t *r,bool mutation=false) {
    String host=header(r,"Host");NetworkState n=networkState();
    String canonical=host;canonical.toLowerCase();if(canonical.endsWith(":80"))canonical.remove(canonical.length()-3);
    bool valid=canonical==String(n.hostname)+".local" || (n.connected&&canonical==n.ip) || (n.apActive&&canonical==n.setupIp);
    if(!valid){fail(r,"Неверный адрес прибора","403 Forbidden");return false;}
    String origin=header(r,"Origin");origin.toLowerCase();if(origin.endsWith(":80"))origin.remove(origin.length()-3);
    if(httpd_req_get_hdr_value_len(r,"Origin") && (origin.length()==0 || origin!=String("http://")+canonical)) {fail(r,"Запрос с другого сайта запрещён","403 Forbidden");return false;}
    if(mutation && header(r,"X-CSRF-Token",40)!=csrf_){fail(r,"Обновите страницу прибора","403 Forbidden");return false;}
    return true;
  }
#if NITROID_OTA
  static esp_err_t otaHandler(httpd_req_t *r) {
    auto &s=self(r);
    auto &ota=s.ota_;
    const bool post=r->method==HTTP_POST;
    // Close on an early rejection so the server never parses a leftover BIN body.
    if(post)httpd_resp_set_hdr(r,"Connection","close");
    if(!s.allowed(r,post))return ESP_FAIL;
    const auto *dest=air_ota::destination();
    const auto network=s.networkState();
    const bool available=dest && network.connected && !network.apActive && !network.setupVisible &&
      !s.fromSetupInterface(r);
    if(!post) {
      char body[256];
      const auto *current=esp_ota_get_running_partition();
      snprintf(body,sizeof body,
        "{\"available\":%s,\"ready\":%s,\"version\":\"%s\",\"slot\":\"%s\",\"bootId\":\"%08lx\",\"maxBytes\":%u}",
        available?"true":"false",ota.ready()?"true":"false",air_ota::Version,
        current && current->address==0x10000?"ota_0":"ota_1",(unsigned long)s.otaBoot_,
        unsigned(air_ota::Capacity+sizeof(air_ota::Header)));
      return json(r,body);
    }
    auto reject=[&](const char *why,const char *status="400 Bad Request")->esp_err_t {
      fail(r,why,status);return ESP_FAIL;
    };
    if(!available)return reject("unavailable","403 Forbidden");
    if(header(r,"X-Nitroid-OTA",2)!="1")return reject("invalid");
    if(!ota.ready())return reject("busy","409 Conflict");
    if(!strcmp(r->uri,"/api/ota/code")) {
      if(r->content_len)return reject("invalid");
      if(!ota.issue())return reject("busy","429 Too Many Requests");
      return json(r,"{\"ok\":true,\"expires\":120}");
    }
    if(header(r,"Content-Type",64)!="application/octet-stream")return reject("invalid");
    if(r->content_len<=sizeof(air_ota::Header) || r->content_len>air_ota::Capacity+sizeof(air_ota::Header) ||
       header(r,"X-OTA-Size",12)!=String((unsigned)r->content_len))return reject("size","413 Content Too Large");
    if(!ota.consume(header(r,"X-OTA-Code",6)))return reject("code","403 Forbidden");
    air_ota::Header h{};
    const char *why=ota.write(r,dest,h);
    if(!why) {
      if(xSemaphoreTake(s.historyMutex_,pdMS_TO_TICKS(3500))==pdTRUE) {
        const bool flushed=s.history_.flush();
        s.refreshHistoryStats();
        xSemaphoreGive(s.historyMutex_);
        if(!flushed)why="write";
      } else why="busy";
    }
    if(!why && esp_ota_set_boot_partition(dest)!=ESP_OK)why="write";
    if(why){ota.cancel();return reject(why);}
    const auto result=json(r,String("{\"ok\":true,\"version\":\"")+h.version+"\"}");
    ota.rebootSoon();
    return result;
  }
#endif
  static bool bodyForm(httpd_req_t *r,Form &f) {
    if(r->content_len>512 || r->content_len<0){fail(r,"Слишком длинный запрос");return false;}
    String type=header(r,"Content-Type");if(!type.startsWith("application/x-www-form-urlencoded")){fail(r,"Ожидается форма");return false;}
    char buffer[513];int total=0;
    while(total<r->content_len){int got=httpd_req_recv(r,buffer+total,r->content_len-total);if(got<=0){fail(r,"Не удалось прочитать запрос");return false;}total+=got;}
    buffer[total]=0;
    if(int(strlen(buffer))!=total){fail(r,"Некорректное тело запроса");return false;}
    if(!parseForm(String(buffer),f)){fail(r,"Некорректная форма");return false;}return true;
  }

  bool mountHistory() {
    if(LittleFS.begin(false))return true;
    const esp_partition_t *p=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_SPIFFS,"spiffs");
    if(!p){strlcpy(storageError_,"Раздел истории отсутствует",sizeof(storageError_));return false;}
    uint8_t bytes[512];bool blank=true;
    for(size_t off=0;off<p->size && blank;off+=sizeof(bytes)) {
      size_t len=std::min(sizeof(bytes),size_t(p->size-off));
      if(esp_partition_read(p,off,bytes,len)!=ESP_OK){blank=false;break;}
      for(size_t i=0;i<len;++i)if(bytes[i]!=0xff){blank=false;break;}
      delay(0);
    }
    if(blank && LittleFS.format() && LittleFS.begin(false)) {Serial0.println("HISTORY formatted_virgin_partition=1");return true;}
    strlcpy(storageError_,"История не подключена; существующие данные не стирались",sizeof(storageError_));return false;
  }
  void refreshHistoryStats() {
    HistoryStats h;
    if(storageReady_) {h.count=history_.count();h.pending=history_.pendingCount();h.unsynced=history_.unsyncedCount();h.bytes=history_.usedBytes();}
    portENTER_CRITICAL(&stateMux_);historyStats_=h;portEXIT_CRITICAL(&stateMux_);
  }
  static void workerEntry(void *arg) {static_cast<MonitorService*>(arg)->work();}
  void work() {
    if(homeSsid_[0]) {WiFi.begin(homeSsid_,homePassword_);lastRetry_=uptime();}
    else startAP();
    networkStarted_=true;
    for(;;) {
      Command c;
      while(xQueueReceive(commandQueue_,&c,0)==pdTRUE) {
        if(c.kind==Command::Setup){manualSetupUntil_=uptime()+300;startAP();}
        else if(c.kind==Command::CloseSetup){manualSetupUntil_=0; if(WiFi.status()==WL_CONNECTED)stopAP();}
        else if(c.kind==Command::Wifi) {
          WifiCredentials requested{}, verified{};
          strlcpy(requested.ssid,c.ssid,sizeof(requested.ssid));
          strlcpy(requested.password,c.password,sizeof(requested.password));
          bool saved=false;
          Preferences p;
          if (p.begin("monitor",false)) {
            saved=p.putBytes("wifi_cfg",&requested,sizeof(requested))==sizeof(requested) &&
                  p.getBytes("wifi_cfg",&verified,sizeof(verified))==sizeof(verified) &&
                  memcmp(&requested,&verified,sizeof(requested))==0;
            p.end();
          }
          if(saved) {
            strlcpy(homeSsid_,requested.ssid,sizeof(homeSsid_));
            strlcpy(homePassword_,requested.password,sizeof(homePassword_));
            Serial0.println("WIFI_CONFIG_SAVED");
            manualSetupUntil_=0;
            if(mdnsRunning_){MDNS.end();mdnsRunning_=false;}
            connectedBefore_=false;
            WiFi.disconnect();WiFi.begin(homeSsid_,homePassword_);lastRetry_=uptime();connectedSince_=0;
          } else Serial0.println("WIFI_CONFIG_FAILED storage");
          wipe(requested.password,sizeof(requested.password));
          wipe(verified.password,sizeof(verified.password));
          wipe(c.password,sizeof(c.password));
        } else if(c.kind==Command::Scan) {
          if(!scanning_) {WiFi.scanDelete();WiFi.scanNetworks(true,false,false,120);portENTER_CRITICAL(&stateMux_);scanning_=true;portEXIT_CRITICAL(&stateMux_);}
        } else if(c.kind==Command::ResetTrend) {
          trendResetEpoch_=epoch();if(!trendResetEpoch_)trendResetEpoch_=1;
          Preferences p;if(p.begin("monitor",false)){p.putUInt("trend_reset",trendResetEpoch_);p.end();}
          Trend t;t.resetEpoch=trendResetEpoch_;portENTER_CRITICAL(&stateMux_);trend_=t;portEXIT_CRITICAL(&stateMux_);
        }
      }
      networkTick();
      serviceSetupDns();
      Packet packet;
      while(xQueueReceive(sampleQueue_,&packet,0)==pdTRUE)aggregate(packet);
      if(storageReady_ && uptime()-lastTrendMs_>=60) {lastTrendMs_=uptime();updateTrend();}
      if(uptime()-lastHealth_>=30) {
        lastHealth_=uptime();HistoryStats h;portENTER_CRITICAL(&stateMux_);h=historyStats_;portEXIT_CRITICAL(&stateMux_);
        Serial0.printf("WEBHEALTH heap=%u min_heap=%u history=%u pending=%u unsynced=%u drops=%lu fs=%s\r\n",ESP.getFreeHeap(),ESP.getMinFreeHeap(),unsigned(h.count),unsigned(h.pending),unsigned(h.unsynced),(unsigned long)droppedSamples(),storageReady_?"OK":storageError_);
      }
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
  static String localUrl(const char *hostname) {return String("http://")+hostname+".local/";}
  bool fromSetupInterface(httpd_req_t *r) const {
    sockaddr_in local{};socklen_t size=sizeof(local);
    return networkState().apActive && getsockname(httpd_req_to_sockfd(r),reinterpret_cast<sockaddr*>(&local),&size)==0 &&
      local.sin_addr.s_addr==inet_addr("192.168.4.1");
  }
  static esp_err_t setupRedirect(httpd_req_t *r) {
    commonHeaders(r);httpd_resp_set_status(r,"302 Found");
    httpd_resp_set_hdr(r,"Location","http://192.168.4.1/");
    return httpd_resp_send(r,"",0);
  }
  static esp_err_t captiveHandler(httpd_req_t *r) {
    if(self(r).fromSetupInterface(r))return setupRedirect(r);
    return fail(r,"Страница не найдена","404 Not Found");
  }
  void stopAP() {
    if(setupDnsSocket_>=0){close(setupDnsSocket_);setupDnsSocket_=-1;}
    WiFi.softAPdisconnect(true);
    portENTER_CRITICAL(&stateMux_);network_.apActive=false;network_.setupVisible=false;portEXIT_CRITICAL(&stateMux_);
  }
  void startAP() {
    NetworkState n=networkState();
    if(!n.apActive) {
      WiFi.mode(WIFI_AP_STA);
      bool ok=WiFi.softAP(n.setupSsid,n.setupPassword,1,false,2);
      portENTER_CRITICAL(&stateMux_);network_.apActive=ok;portEXIT_CRITICAL(&stateMux_);
      if(ok) {
        Serial0.printf("APSETUP ssid=%s password_on_screen=1 url=http://192.168.4.1/\r\n",n.setupSsid);
        setupDnsSocket_=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(setupDnsSocket_>=0) {
          sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(53);addr.sin_addr.s_addr=inet_addr("192.168.4.1");
          if(bind(setupDnsSocket_,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))!=0 || fcntl(setupDnsSocket_,F_SETFL,O_NONBLOCK)<0) {
            close(setupDnsSocket_);setupDnsSocket_=-1;
          }
        }
      }
    }
    connectedSince_=uptime();
  }
  void serviceSetupDns() {
    if(setupDnsSocket_<0)return;
    uint8_t packet[512];sockaddr_in peer{};socklen_t size=sizeof(peer);
    const int count=recvfrom(setupDnsSocket_,packet,sizeof(packet),0,reinterpret_cast<sockaddr*>(&peer),&size);
    if(count<=0 || (ntohl(peer.sin_addr.s_addr)&0xffffff00U)!=0xc0a80400U)return;
    const size_t bytes=network_setup::dnsReply(packet,size_t(count),sizeof(packet));
    if(bytes)sendto(setupDnsSocket_,packet,bytes,0,reinterpret_cast<sockaddr*>(&peer),size);
  }
  void networkTick() {
    const uint32_t now=uptime();
    char rename[64]{};
    portENTER_CRITICAL(&stateMux_);
    if(networkRestartAt_ && int32_t(now-networkRestartAt_)>=0) {
      strlcpy(rename,hostname_,sizeof(rename));strlcpy(network_.hostname,hostname_,sizeof(network_.hostname));networkRestartAt_=0;
    }
    portEXIT_CRITICAL(&stateMux_);
    if(rename[0]) {
      if(mdnsRunning_){MDNS.end();mdnsRunning_=false;}
      connectedBefore_=false;WiFi.disconnect();WiFi.setHostname(rename);if(!WiFi.STA.setHostname(rename))Serial0.println("NETWORK hostname_apply_failed=1");
      if(homeSsid_[0])WiFi.begin(homeSsid_,homePassword_);
      lastRetry_=now;lastMdnsTry_=0;
    }
    bool connected=WiFi.status()==WL_CONNECTED;
    NetworkState n=networkState();n.connected=connected;
    strlcpy(n.ssid,homeSsid_,sizeof(n.ssid));
    if(connected) {
      strlcpy(n.ip,WiFi.localIP().toString().c_str(),sizeof(n.ip));strlcpy(n.ssid,WiFi.SSID().c_str(),sizeof(n.ssid));n.rssi=WiFi.RSSI();
      if(!connectedBefore_) {Serial0.printf("NETWORK connected=1 ip=%s url=http://%s/\r\n",n.ip,n.ip);connectedSince_=now;}
      if(!mdnsRunning_ && (!lastMdnsTry_ || now-lastMdnsTry_>=10)) {
        lastMdnsTry_=now;mdnsRunning_=MDNS.begin(n.hostname);if(mdnsRunning_)MDNS.addService("http","tcp",80);
      }
      if(mdnsRunning_) {char advertised[64]{};if(mdns_hostname_get(advertised)==ESP_OK && advertised[0])strlcpy(n.hostname,advertised,sizeof(n.hostname));}
      disconnectedSince_=0;
      if(!ntpStarted_){configTime(0,0,"pool.ntp.org","time.cloudflare.com");ntpStarted_=true;}
      if(n.apActive && now>=manualSetupUntil_ && now-connectedSince_>=120){stopAP();n.apActive=false;Serial0.println("APSETUP disabled_after_sta=1");}
    } else {
      n.ip[0]=0;n.rssi=0;
      if(mdnsRunning_){MDNS.end();mdnsRunning_=false;}
      if(connectedBefore_)Serial0.println("NETWORK connected=0 sensors_continue=1");
      if(!disconnectedSince_)disconnectedSince_=now;
      if(homeSsid_[0] && now-lastRetry_>=30){WiFi.reconnect();lastRetry_=now;}
      if(!n.apActive && now-disconnectedSince_>=30){startAP();n.apActive=networkState().apActive;}
    }
    n.setupVisible=n.apActive && (!connected || now<manualSetupUntil_);
    connectedBefore_=connected;
    portENTER_CRITICAL(&stateMux_);network_=n;portEXIT_CRITICAL(&stateMux_);
    if(scanning_) {
      int count=WiFi.scanComplete();
      if(count!=WIFI_SCAN_RUNNING) {
        ScanRow rows[20];unsigned used=0;
        for(int i=0;i<count && used<20;++i){String ssid=WiFi.SSID(i);if(!ssid.length())continue;bool duplicate=false;for(unsigned j=0;j<used;++j)if(ssid==rows[j].ssid)duplicate=true;if(duplicate)continue;strlcpy(rows[used].ssid,ssid.c_str(),sizeof(rows[used].ssid));rows[used].rssi=WiFi.RSSI(i);rows[used].secure=WiFi.encryptionType(i)!=WIFI_AUTH_OPEN;++used;}
        portENTER_CRITICAL(&stateMux_);memcpy(scanRows_,rows,sizeof(rows));scanCount_=used;scanning_=false;lastScan_=now;portEXIT_CRITICAL(&stateMux_);
        WiFi.scanDelete();
      }
    }
  }
  void aggregate(const Packet &p) {
    bool jump=lastPacketEpoch_ && p.epoch && abs(int64_t(p.epoch)-lastPacketEpoch_-int64_t(p.uptime-lastPacketUptime_))>3;
    if(jump || p.uptime<lastPacketUptime_){finishAggregate();session_=esp_random();historyLight_.reset();}
    lastPacketEpoch_=p.epoch;lastPacketUptime_=p.uptime;
    uint32_t minute=p.uptime/60;
    if(aggregate_.active && aggregate_.minute!=minute)finishAggregate();
    if(!aggregate_.active){aggregate_=Aggregate{};aggregate_.active=true;aggregate_.minute=minute;aggregate_.firstEpoch=p.epoch;aggregate_.firstUptime=p.uptime;aggregate_.session=session_;aggregate_.lastUptime=UINT32_MAX;}
    if(aggregate_.lastUptime==p.uptime)return;
    aggregate_.lastUptime=p.uptime;
    if(!p.epoch || !aggregate_.firstEpoch || abs(int64_t(p.epoch)-aggregate_.firstEpoch-int64_t(p.uptime-aggregate_.firstUptime))>3)aggregate_.timeConsistent=false;
    const Sample &s=p.sample;
    const float value[7]={float(s.co2Raw),s.temperature,s.humidity,s.pressurePa,float(s.vocIndex),float(s.noxIndex),s.illuminanceLux};
    const bool valid[7]={s.co2Valid&&s.co2Raw<=10000,s.temperatureValid&&s.temperature>=-40&&s.temperature<=125,s.humidityValid&&s.humidity>=0&&s.humidity<=100,s.pressureValid&&s.pressurePa>=30000&&s.pressurePa<=110000,
      s.vocValid&&s.vocIndex>=1&&s.vocIndex<=500,s.noxValid&&s.noxIndex>=1&&s.noxIndex<=500,
      s.illuminanceValid&&s.illuminanceLux>=0&&s.illuminanceLux<=120000};
    for(unsigned i=0;i<7;++i)if(valid[i]&&isfinite(value[i])){aggregate_.sum[i]+=value[i];++aggregate_.count[i];}
  }
  void finishAggregate() {
    if(!aggregate_.active)return;
    HistoryRecord r{};r.session=aggregate_.session;r.uptimeSec=(aggregate_.minute+1)*60;
    if(aggregate_.timeConsistent && aggregate_.firstEpoch){r.epoch=aggregate_.firstEpoch+(r.uptimeSec-aggregate_.firstUptime);r.flags|=FLAG_TIME;}
    if(aggregate_.count[0]>=45){r.flags|=FLAG_CO2;r.co2=lround(aggregate_.sum[0]/aggregate_.count[0]);}
    if(aggregate_.count[1]>=45){r.flags|=FLAG_TEMP;r.tempCenti=lround(100*aggregate_.sum[1]/aggregate_.count[1]);}
    if(aggregate_.count[2]>=45){r.flags|=FLAG_RH;r.rhCenti=lround(100*aggregate_.sum[2]/aggregate_.count[2]);}
    if(aggregate_.count[3]>=45){r.flags|=FLAG_PRESSURE;r.pressurePa=lround(aggregate_.sum[3]/aggregate_.count[3]);}
    if(aggregate_.count[4]>=45){r.flags|=FLAG_VOC;r.vocIndex=lround(aggregate_.sum[4]/aggregate_.count[4]);}
    if(aggregate_.count[5]>=45){r.flags|=FLAG_NOX;r.noxIndex=lround(aggregate_.sum[5]/aggregate_.count[5]);}
    const bool lightValid=aggregate_.count[6]>=45;
    const auto light=historyLight_.add(aggregate_.session,aggregate_.minute,lightValid,
      lightValid?float(aggregate_.sum[6]/aggregate_.count[6]):0.0f);
    if(light.valid){r.flags|=FLAG_LIGHT;r.illuminanceDeciLux=lround(light.lux*10.0f);}
    aggregate_.active=false;
    if(storageReady_) {
      xSemaphoreTake(historyMutex_,portMAX_DELAY);
      history_.append(r);
      portENTER_CRITICAL(&stateMux_);
      // append may only buffer. A previous write error remains relevant until
      // the store actually flushes and verifies the pending records.
      strlcpy(storageError_,history_.error(),sizeof(storageError_));
      portEXIT_CRITICAL(&stateMux_);
      refreshHistoryStats();xSemaphoreGive(historyMutex_);
    }
  }
  void updateTrend() {
    struct Context {uint32_t now,reset;double sum[4]{};unsigned count[4]{};uint32_t target[4]{};uint32_t session[4]{};bool mixed[4]{};unsigned visited=0;} c{};
    c.now=epoch();c.reset=trendResetEpoch_;
    Trend result;result.resetEpoch=c.reset;
    result.computedEpoch=c.now;result.computedUptime=uptime();
    if(c.now) {
      c.target[0]=c.now;c.target[1]=c.now-10800;c.target[2]=c.now-21600;c.target[3]=c.now-86400;
      xSemaphoreTake(historyMutex_,portMAX_DELAY);
      result.historyReadOk=history_.visit([](const HistoryRecord &r,void *arg)->bool {
        auto &c=*static_cast<Context*>(arg);
        if((++c.visited&63)==0)vTaskDelay(1);
        if((r.flags&(FLAG_TIME|FLAG_PRESSURE))!=(FLAG_TIME|FLAG_PRESSURE)||r.epoch<c.reset)return true;
        for(unsigned i=0;i<4;++i)if(r.epoch<=c.target[i] && c.target[i]-r.epoch<300){if(c.count[i]&&c.session[i]!=r.session)c.mixed[i]=true;c.session[i]=r.session;c.sum[i]+=r.pressurePa/100.0;c.count[i]++;}return true;
      },&c);
      xSemaphoreGive(historyMutex_);
      for(unsigned i=1;i<4;++i)if(c.count[0]>=4&&c.count[i]>=4&&!c.mixed[0]&&!c.mixed[i]&&c.session[0]==c.session[i])result.delta[i-1]=c.sum[0]/c.count[0]-c.sum[i]/c.count[i];
    }
    portENTER_CRITICAL(&stateMux_);trend_=result;portEXIT_CRITICAL(&stateMux_);
  }

  static esp_err_t rootHandler(httpd_req_t *r) {
    auto &s=self(r);
    if(s.fromSetupInterface(r)) {String host=header(r,"Host");if(host!="192.168.4.1" && host!="192.168.4.1:80")return setupRedirect(r);}
    if(!s.allowed(r))return ESP_OK;commonHeaders(r);
    httpd_resp_set_type(r,"text/html; charset=utf-8");httpd_resp_set_hdr(r,"Content-Encoding","gzip");
    httpd_resp_set_hdr(r,"Content-Security-Policy","default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'");
    return httpd_resp_send(r,reinterpret_cast<const char*>(WEB_INDEX_GZ),WEB_INDEX_GZ_LEN);
  }
  static esp_err_t opticsHandler(httpd_req_t *r) {
    auto &s = self(r); if (!s.allowed(r)) return ESP_OK;
    OpticalState o; DisplayState d; uint32_t published,publishedMs;
    portENTER_CRITICAL(&s.stateMux_); o=s.optics_; d=s.display_; published=s.opticsPublished_; publishedMs=s.opticsPublishedMs_; portEXIT_CRITICAL(&s.stateMux_);
    const bool recent=uptime()-published<=5;
    const uint32_t nowMs=millis();
    const bool distanceRecent=uint32_t(nowMs-publishedMs)<=3000;
    const bool distanceSampleRecent=uint32_t(nowMs-o.distanceLastGoodMs)<1500;
    const bool distanceEnabled=d.distanceMode!=1;
    const bool distanceValid=distanceEnabled&&o.distanceRunning&&o.distancePresent&&o.distanceReady&&o.distanceValid&&distanceRecent&&distanceSampleRecent;
    String out; out.reserve(1000);
    out="{\"mode\":"+String(d.distanceMode)+",\"distance_enabled\":"+String(distanceEnabled?"true":"false")+",\"distance_running\":"+String(o.distanceRunning&&distanceRecent?"true":"false")+",\"veml7700\":{\"present\":"+String(o.lightPresent?"true":"false")+
      ",\"valid\":"+String(o.lightValid&&recent?"true":"false")+
      ",\"lux\":"+num(o.lux,o.lightValid&&recent,2)+",\"raw\":"+String(o.lightRaw)+
      ",\"status\":"+quote(o.lightStatus)+",\"io_errors\":"+String(o.lightErrors)+"},";
    out+="\"apds9960\":{\"present\":"+String(o.gesturePresent?"true":"false")+
      ",\"ready\":"+String(o.gestureReady&&recent?"true":"false")+
      ",\"chip_id\":"+String(o.gestureId)+",\"last_gesture\":"+quote(o.lastGesture)+
      ",\"gesture_count\":"+String(o.gestureCount)+",\"status\":"+quote(o.gestureStatus)+
      ",\"height_gesture_count\":"+String(o.heightGestureCount)+",\"last_height_gesture\":"+quote(o.lastHeightGesture)+
      ",\"height_armed\":"+String(o.heightArmed&&recent?"true":"false")+
      ",\"io_errors\":"+String(o.gestureErrors)+",\"fifo_overflows\":"+String(o.fifoOverflows)+
      ",\"session_timeouts\":"+String(o.sessionTimeouts)+"},";
    out+="\"vl53l0x\":{\"present\":"+String(o.distancePresent?"true":"false")+
      ",\"ready\":"+String(o.distanceReady&&distanceRecent?"true":"false")+
      ",\"valid\":"+String(distanceValid?"true":"false")+
      ",\"distance_mm\":"+(distanceValid?String(o.distanceMm):String("null"))+
      ",\"range_status\":"+String(o.rangeStatus)+",\"io_errors\":"+String(o.distanceErrors)+
      ",\"timeouts\":"+String(o.distanceTimeouts)+",\"count\":"+String(o.distanceCount)+
      ",\"status\":"+quote(distanceRecent&&(!distanceEnabled||!o.distanceValid||distanceSampleRecent)?o.distanceStatus:"stale")+"},";
    out+="\"gesture_actions_enabled\":"+String((d.gestureScreen||d.gestureBrightness)&&distanceEnabled&&o.distanceRunning&&o.distancePresent&&o.distanceReady&&distanceRecent?"true":"false")+"}";
    return json(r,out);
  }
  static esp_err_t boardLightHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,r->method==HTTP_POST))return ESP_OK;
    if(r->method==HTTP_GET) {
      const auto light=s.boardLightState();char color[7];snprintf(color,sizeof(color),"%06lX",(unsigned long)light.color);
      return json(r,"{\"available\":"+String(s.boardLightAvailable_?"true":"false")+",\"on\":"+String(light.on?"true":"false")+
        ",\"brightness\":"+String(light.brightness)+",\"color\":"+quote(color)+
        ",\"mode\":"+quote(light.mode==1?"co2":"manual")+"}");
    }
    if(!s.boardLightAvailable_)return fail(r,"Подсветка платы недоступна","503 Service Unavailable");
    Form f;if(!bodyForm(r,f))return ESP_OK;
    BoardLightConfig c;String value,mode;uint32_t brightness;
    // Older clients may omit mode; keep the current selection in that case.
    c.mode=s.boardLightState().mode;
    const bool hasMode=f.get("mode",mode);
    if(hasMode) {
      if(mode=="manual")c.mode=0;else if(mode=="co2")c.mode=1;
      else return fail(r,"Выберите свой цвет или индикатор CO2");
    }
    auto boolean=[&f](const char *key,uint8_t &out)->bool {
      String v;if(!f.get(key,v))return false;
      if(v=="true")out=1;else if(v=="false")out=0;else return false;return true;
    };
    if(f.count!=(hasMode?4u:3u)||!boolean("on",c.on)||
       !f.get("brightness",value)||!unsignedNumber(value,brightness)||brightness<1||brightness>100||
       !f.get("color",value)||!rgbHex(value,c.color))return fail(r,"Проверьте режим, яркость 1–100 и цвет RGB (6 hex)");
    c.brightness=uint8_t(brightness);
    Preferences p;if(!p.begin("monitor",false))return fail(r,"Не удалось сохранить подсветку","503 Service Unavailable");
    BoardLightConfig verified;
    const bool saved=p.putBytes("board_light",&c,sizeof(c))==sizeof(c)&&
      p.getBytesLength("board_light")==sizeof(c)&&p.getBytes("board_light",&verified,sizeof(verified))==sizeof(verified)&&
      memcmp(&c,&verified,sizeof(c))==0;
    p.end();if(!saved)return fail(r,"Ошибка записи подсветки","503 Service Unavailable");
    portENTER_CRITICAL(&s.stateMux_);s.boardLight_=boardLightFromConfig(c);portEXIT_CRITICAL(&s.stateMux_);
    return json(r,"{\"ok\":true}");
  }
  static esp_err_t lightRulesHandler(httpd_req_t *r) {
    auto& s=self(r);if(!s.allowed(r,r->method==HTTP_POST))return ESP_OK;
    if(r->method==HTTP_GET) {
      const auto c=s.lightRulesConfig();String out;out.reserve(1300);
      out="{\"version\":1,\"enabled\":"+String(c.enabled?"true":"false")+",\"rules\":[";
      for(uint8_t i=0;i<c.count;++i) {
        if(i)out+=',';const auto& rule=c.rules[i];
        out+="{\"enabled\":"+String(rule.enabled?"true":"false")+",\"op\":"+quote(rule.op==light_rules::Comparison::Lt?"lt":"gt")+
          ",\"threshold_lux\":"+String(rule.thresholdLux)+",\"text\":"+quote(rule.text)+"}";
      }
      return json(r,out+"]}");
    }
    if(r->content_len<0||r->content_len>4096)return fail(r,"Слишком длинный список подсказок");
    if(!header(r,"Content-Type").startsWith("application/x-www-form-urlencoded"))return fail(r,"Ожидается форма");
    String body;if(!body.reserve(r->content_len+1))return fail(r,"Недостаточно памяти","503 Service Unavailable");
    char chunk[193];int total=0;
    while(total<r->content_len) {
      const int got=httpd_req_recv(r,chunk,std::min(int(sizeof(chunk)-1),int(r->content_len)-total));
      if(got<=0)return fail(r,"Не удалось прочитать запрос");
      chunk[got]=0;body+=chunk;total+=got;
      if(int(body.length())!=total)return fail(r,"Некорректное тело запроса");
    }
    FormFields<27> f;if(!parseForm(body,f))return fail(r,"Некорректный список подсказок");
    light_rules::Config c;String value;uint32_t number;
    auto enabled=[&f](const char* key,uint8_t& target)->bool {
      String v;if(!f.get(key,v))return false;
      if(v=="true")target=1;else if(v=="false")target=0;else return false;return true;
    };
    if(!f.get("version",value)||!unsignedNumber(value,number)||number!=1||!enabled("enabled",c.enabled)||
       !f.get("count",value)||!unsignedNumber(value,number)||number>light_rules::MaxRules)
      return fail(r,"Проверьте версию, режим и число правил (до 6)");
    c.count=uint8_t(number);
    if(f.count!=3+4*unsigned(c.count))return fail(r,"Лишние или пропущенные поля правила");
    for(uint8_t i=0;i<c.count;++i) {
      const String prefix=String("r")+String(i)+"_";auto& rule=c.rules[i];
      if(!enabled((prefix+"enabled").c_str(),rule.enabled)||!f.get((prefix+"op").c_str(),value))return fail(r,"Неполное правило");
      if(value=="lt")rule.op=light_rules::Comparison::Lt;else if(value=="gt")rule.op=light_rules::Comparison::Gt;else return fail(r,"Условие: lt или gt");
      if(!f.get((prefix+"lux").c_str(),value)||!unsignedNumber(value,number)||number>light_rules::MaxThresholdLux)return fail(r,"Порог: целое число от 0 до 120000 лк");
      rule.thresholdLux=number;
      if(!f.get((prefix+"text").c_str(),value))return fail(r,"Введите текст подсказки");
      value.trim();if(!value.length()||value.length()>light_rules::MaxTextBytes)return fail(r,"Текст: до 64 символов и 128 байт UTF-8");
      strlcpy(rule.text,value.c_str(),sizeof(rule.text));
    }
    if(!light_rules::validConfig(c))return fail(r,"Текст: до 64 символов, без переводов строки");
    Preferences p;if(!p.begin("monitor",false))return fail(r,"Не удалось сохранить подсказки","503 Service Unavailable");
    light_rules::Config verified;
    const bool saved=p.putBytes("light_rules",&c,sizeof(c))==sizeof(c)&&
      p.getBytesLength("light_rules")==sizeof(c)&&p.getBytes("light_rules",&verified,sizeof(verified))==sizeof(verified)&&
      memcmp(&c,&verified,sizeof(c))==0;
    p.end();if(!saved)return fail(r,"Ошибка записи подсказок","503 Service Unavailable");
    portENTER_CRITICAL(&s.stateMux_);s.lightRules_=c;++s.lightRulesRevision_;s.lightAlerts_=light_rules::Snapshot{};s.lightAlerts_.enabled=c.enabled;portEXIT_CRITICAL(&s.stateMux_);
    return json(r,"{\"ok\":true}");
  }
  static esp_err_t statusHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r))return ESP_OK;
    Sample a;DisplayState d;OpticalState o;GasState g;NetworkState n;HistoryStats h;Trend t;light_rules::Config rules;light_rules::Snapshot alerts;char name[33],error[96];uint32_t published,opticsPublished,runtimePublished,gasPublished;uint8_t effective;bool autoActive;
    portENTER_CRITICAL(&s.stateMux_);a=s.latest_;d=s.display_;o=s.optics_;g=s.gas_;gasPublished=s.gasPublishedMs_;n=s.network_;h=s.historyStats_;t=s.trend_;rules=s.lightRules_;alerts=s.lightAlerts_;published=s.latestUptime_;opticsPublished=s.opticsPublished_;runtimePublished=s.displayRuntimePublished_;effective=s.effectiveBrightness_;autoActive=s.autoActive_;strlcpy(name,s.name_,sizeof(name));strlcpy(error,s.storageError_,sizeof(error));portEXIT_CRITICAL(&s.stateMux_);
    uint32_t stale=uptime()-published;bool recent=stale<=5;
    const uint32_t lightAge=uptime()-opticsPublished;
    const bool lightValid=o.lightPresent&&o.lightValid&&lightAge<=5&&isfinite(o.lux)&&o.lux>=0;
    autoActive=autoActive&&d.on&&d.autoBrightness&&s.displayAutoAvailable_&&uptime()-runtimePublished<=5;
    auto age=[stale](uint32_t v)->String {return v==UINT32_MAX?String("null"):String(v+stale);};
    const uint32_t gasNow=millis(),gasAge=uint32_t(gasNow-g.lastGoodMs);
    const bool gasFresh=g.present&&g.ready&&g.okCount&&gasAge<=2500&&uint32_t(gasNow-gasPublished)<=2500;
    const String gasAgeJson=g.okCount?String(gasAge/1000):String("null");
    String out;out.reserve(2800);
    out="{\"device\":{"+languageFields(d.language)+",\"name\":"+quote(name)+",\"version\":\"tft35-ota\",\"id\":"+quote(s.id_)+",\"uptime_s\":"+String(uptime())+",\"epoch\":"+String(epoch())+",\"clock_valid\":"+(epoch()?"true":"false")+",\"free_heap\":"+String(ESP.getFreeHeap())+"},";
    out+="\"network\":{\"hostname\":"+quote(n.hostname)+",\"local_url\":"+quote(localUrl(n.hostname).c_str())+",\"setup_visible\":"+(n.setupVisible?"true":"false")+",\"connected\":"+String(n.connected?"true":"false")+",\"ssid\":"+quote(n.ssid)+",\"ip\":"+quote(n.ip)+",\"rssi\":"+String(n.rssi)+",\"setup_ssid\":"+quote(n.setupSsid)+",\"setup_ip\":"+quote(n.setupIp)+",\"setup_active\":"+(n.apActive?"true":"false")+"},";
    out+="\"sensors\":{\"co2\":{\"value\":"+num(a.co2Raw,a.co2Valid&&recent,0)+",\"raw\":"+String(a.co2Raw)+",\"valid\":"+(a.co2Valid&&recent?"true":"false")+",\"error_code\":"+String(a.co2Error)+",\"age_s\":"+age(a.co2Age)+"},";
    out+="\"temperature\":{\"value\":"+num(a.temperature,a.temperatureValid&&recent)+",\"valid\":"+(a.temperatureValid&&recent?"true":"false")+",\"age_s\":"+age(a.temperatureAge)+"},";
    out+="\"humidity\":{\"value\":"+num(a.humidity,a.humidityValid&&recent)+",\"valid\":"+(a.humidityValid&&recent?"true":"false")+",\"age_s\":"+age(a.humidityAge)+"},";
    const bool pressureFresh=a.pressureValid&&stale<5&&a.pressureAge<5-stale&&isfinite(a.pressurePa)&&a.pressurePa>=30000&&a.pressurePa<=110000;
    const float shownPressure=pressure_reference::displayedPa(a.pressurePa,d.pressure);
    out+="\"pressure\":{\"value\":"+num(a.pressurePa/100,pressureFresh)+",\"mmhg\":"+num(a.pressurePa/133.322387415f,pressureFresh)+
      ",\"display_value\":"+num(shownPressure/100,pressureFresh)+",\"display_mmhg\":"+num(shownPressure/133.322387415f,pressureFresh)+
      ",\"sea_level_hpa\":"+num(pressure_reference::seaLevelPa(a.pressurePa,d.pressure.altitudeM)/100,pressureFresh)+
      ",\"reference\":"+quote(pressure_reference::name(d.pressure))+",\"altitude_m\":"+String(d.pressure.altitudeM,1)+
      ",\"valid\":"+(pressureFresh?"true":"false")+",\"age_s\":"+age(a.pressureAge)+"},";
    out+="\"illuminance\":{\"value\":"+num(o.lux,lightValid,1)+",\"valid\":"+(lightValid?"true":"false")+",\"age_s\":"+String(lightAge)+"}";
    for(uint8_t i=0;i<2;++i) {
      const uint16_t value=i?g.noxIndex:g.vocIndex;
      const bool valid=gasFresh&&(i?g.noxValid:g.vocValid)&&value>=1&&value<=500;
      out+=String(",\"")+(i?"nox_index":"voc_index")+"\":{\"value\":"+num(value,valid,0)+",\"valid\":"+(valid?"true":"false")+",\"age_s\":"+gasAgeJson+"}";
    }
    out+="},\"gas\":{\"present\":"+String(g.present?"true":"false")+",\"ready\":"+(g.ready?"true":"false")+",\"fresh\":"+(gasFresh?"true":"false")+",\"status\":"+quote(g.status)+",\"compensated\":"+(g.compensated&&gasFresh?"true":"false")+",\"raw_voc\":"+num(g.rawVoc,gasFresh,0)+",\"raw_nox\":"+num(g.rawNox,gasFresh,0)+",\"ok_count\":"+String(g.okCount)+",\"io_errors\":"+String(g.ioErrors)+",\"crc_errors\":"+String(g.crcErrors)+"},";
    out+="\"display\":{\"on\":"+String(d.on?"true":"false")+",\"brightness\":"+String(d.brightness)+",\"auto_min_brightness\":"+String(d.autoMinBrightness)+",\"pressure_unit\":"+quote(d.pressureMmhg?"mmhg":"hpa")+",\"pressure_reference\":"+quote(pressure_reference::name(d.pressure))+",\"pressure_altitude_m\":"+String(d.pressure.altitudeM,1)+",\"brightness_available\":"+String(s.displayBrightnessAvailable_?"true":"false")+",\"auto_available\":"+String(s.displayAutoAvailable_?"true":"false")+",\"auto_brightness\":"+String(d.autoBrightness?"true":"false")+",\"gesture_screen\":"+String(d.gestureScreen?"true":"false")+",\"distance_mode\":"+String(d.distanceMode)+",\"gesture_brightness\":"+String(d.gestureBrightness?"true":"false")+",\"effective_brightness\":"+String(d.on?effective:0)+",\"auto_active\":"+String(autoActive?"true":"false")+"},";
    const bool alertsValid=lightValid&&alerts.lightValid&&uint32_t(millis()-alerts.updatedMs)<=5000;
    out+="\"light_alerts\":{\"enabled\":"+String(rules.enabled?"true":"false")+",\"valid\":"+String(alertsValid?"true":"false")+",\"active\":[";
    bool firstAlert=true;
    if(rules.enabled&&alertsValid)for(uint8_t i=0;i<rules.count;++i)if(alerts.activeMask&(1u<<i)) {
      if(!firstAlert)out+=',';firstAlert=false;
      out+="{\"index\":"+String(i)+",\"text\":"+quote(rules.rules[i].text)+"}";
    }
    out+="]},";
    const bool trendUsable=pressure_weather::cacheUsable(s.storageReady_&&!error[0],
        t.historyReadOk,uptime(),epoch(),t.computedUptime,t.computedEpoch,
        a.pressureValid,published,a.pressureAge);
    if(!trendUsable)for(float &delta:t.delta)delta=NAN;
    const auto kind=pressure_weather::classify(t.delta[0]);
    const char *dir=pressure_weather::direction(t.delta[0]),
        *weather=pressure_weather::code(kind),*desc=pressure_weather::description(kind);
    out+="\"pressure_trend\":{\"delta_3h\":"+num(t.delta[0],true)+",\"delta_6h\":"+num(t.delta[1],true)+",\"delta_24h\":"+num(t.delta[2],true)+",\"direction\":"+quote(dir)+",\"weather\":"+quote(weather)+",\"description\":"+quote(desc)+",\"reset_epoch\":"+String(t.resetEpoch)+"},";
    out+="\"history\":{\"record_version\":"+String(HISTORY_VERSION)+",\"gas_interval_s\":60,\"illuminance_interval_s\":1800,\"count\":"+String(unsigned(h.count))+",\"capacity\":10080,\"used_bytes\":"+String(unsigned(h.bytes))+",\"pending\":"+String(unsigned(h.pending))+",\"unsynced_count\":"+String(unsigned(h.unsynced))+",\"ready\":"+(s.storageReady_?"true":"false")+",\"error\":"+quote(error)+",\"dropped_samples\":"+String(s.droppedSamples())+"},\"csrf\":"+quote(s.csrf_)+"}";
    return json(r,out);
  }
  static String mqttPayload(void *owner) {
    auto &s=*static_cast<MonitorService*>(owner);
    Sample a;OpticalState o;GasState g;DisplayState d;char name[33];
    uint32_t published,opticsPublished,gasPublished;uint8_t effective;
    portENTER_CRITICAL(&s.stateMux_);
    a=s.latest_;o=s.optics_;g=s.gas_;d=s.display_;published=s.latestUptime_;
    opticsPublished=s.opticsPublished_;gasPublished=s.gasPublishedMs_;effective=s.effectiveBrightness_;
    strlcpy(name,s.name_,sizeof(name));portEXIT_CRITICAL(&s.stateMux_);
    const uint32_t now=uptime(),stale=now-published,nowMs=millis();
    auto fresh=[stale](uint32_t age){return stale<5&&age<5-stale;};
    const bool gasFresh=g.present&&g.ready&&g.okCount&&uint32_t(nowMs-g.lastGoodMs)<=2500&&uint32_t(nowMs-gasPublished)<=2500;
    const bool lightFresh=o.lightPresent&&o.lightValid&&now-opticsPublished<=5&&isfinite(o.lux)&&o.lux>=0;
    const bool distanceFresh=o.distanceRunning&&o.distanceValid&&now-opticsPublished<=2&&uint32_t(nowMs-o.distanceLastGoodMs)<=1500;
    String out;out.reserve(900);
    out="{\"schema\":1,\"device_id\":"+quote(s.id_)+",\"name\":"+quote(name)+",\"firmware\":\"tft35-ota\",\"epoch\":"+(epoch()?String(epoch()):String("null"))+
      ",\"uptime_s\":"+String(now)+",\"co2_ppm\":"+num(a.co2Raw,a.co2Valid&&!a.co2Error&&fresh(a.co2Age),0)+
      ",\"temperature_c\":"+num(a.temperature,a.temperatureValid&&fresh(a.temperatureAge),1)+
      ",\"humidity_pct\":"+num(a.humidity,a.humidityValid&&fresh(a.humidityAge),1)+
      ",\"pressure_hpa\":"+num(a.pressurePa/100,a.pressureValid&&fresh(a.pressureAge),1)+
      ",\"pressure_sea_level_hpa\":"+num(pressure_reference::seaLevelPa(a.pressurePa,d.pressure.altitudeM)/100,a.pressureValid&&fresh(a.pressureAge),1)+
      ",\"pressure_display_hpa\":"+num(pressure_reference::displayedPa(a.pressurePa,d.pressure)/100,a.pressureValid&&fresh(a.pressureAge),1)+
      ",\"pressure_reference\":"+quote(pressure_reference::name(d.pressure))+",\"pressure_altitude_m\":"+String(d.pressure.altitudeM,1)+
      ",\"illuminance_lux\":"+num(o.lux,lightFresh,1)+
      ",\"voc_index\":"+num(g.vocIndex,gasFresh&&g.vocValid&&g.vocIndex>=1&&g.vocIndex<=500,0)+
      ",\"nox_index\":"+num(g.noxIndex,gasFresh&&g.noxValid&&g.noxIndex>=1&&g.noxIndex<=500,0)+
      ",\"distance_mm\":"+num(o.distanceMm,distanceFresh,0)+
      ",\"screen_on\":"+(d.on?"true":"false")+",\"brightness_pct\":"+String(d.on?effective:0)+
      ",\"rssi_dbm\":"+String(WiFi.RSSI())+"}";
    return out;
  }
  static esp_err_t mqttHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,r->method==HTTP_POST))return ESP_OK;
    auto c=std::unique_ptr<air_mqtt::Config>(new(std::nothrow) air_mqtt::Config);
    air_mqtt::Status st;
    if(!c||!s.mqtt_.snapshot(*c,st))return fail(r,"MQTT временно недоступен","503 Service Unavailable");
    struct Scrub {air_mqtt::Config *p;~Scrub(){air_mqtt::wipe(p,sizeof(*p));}} scrub{c.get()};
    if(r->method==HTTP_GET) {
      String out;out.reserve(1200+strlen(c->ca));
      out="{\"enabled\":"+String(c->enabled?"true":"false")+",\"host\":"+quote(c->host)+",\"port\":"+String(c->port)+
        ",\"tls\":"+(c->tls?"true":"false")+",\"username\":"+quote(c->username)+",\"has_password\":"+(c->password[0]?"true":"false")+
        ",\"topic_prefix\":"+quote(c->prefix)+",\"interval_s\":"+String(c->interval)+",\"ca_cert\":"+quote(c->ca)+
        ",\"status\":{\"state\":"+quote(st.state)+",\"detail\":"+quote(st.detail)+",\"connected\":"+(st.connected?"true":"false")+
        ",\"last_publish_age_s\":"+(st.count?String(uint32_t(millis()-st.lastPublishMs)/1000):String("null"))+
        ",\"publish_count\":"+String(st.count)+"},\"topics\":{\"state\":"+quote((String(c->prefix)+"/state").c_str())+
        ",\"availability\":"+quote((String(c->prefix)+"/availability").c_str())+"}}";
      return json(r,out);
    }
    if(r->content_len<=0||r->content_len>16000)return fail(r,"Слишком длинный запрос MQTT");
    if(!header(r,"Content-Type").startsWith("application/x-www-form-urlencoded"))return fail(r,"Ожидается форма");
    auto body=std::unique_ptr<char[]>(new(std::nothrow) char[r->content_len+1]);
    if(!body)return fail(r,"Недостаточно памяти","503 Service Unavailable");
    int total=0;
    while(total<r->content_len){int got=httpd_req_recv(r,body.get()+total,r->content_len-total);if(got<=0){air_mqtt::wipe(body.get(),total);return fail(r,"Не удалось прочитать запрос");}total+=got;}
    body[total]=0;FormFields<11> f;String encoded(body.get());air_mqtt::wipe(body.get(),total);body.reset();
    const bool parsed=int(encoded.length())==total&&parseForm(encoded,f);
    for(size_t i=0;i<encoded.length();++i)encoded.setCharAt(i,0);encoded="";
    struct FormScrub {FormFields<11> &f;~FormScrub(){for(unsigned i=0;i<f.count;++i)if(f.key[i]=="password")for(size_t j=0;j<f.value[i].length();++j)f.value[i].setCharAt(j,0);}} formScrub{f};
    if(!parsed)return fail(r,"Некорректная форма MQTT");
    for(unsigned i=0;i<f.count;++i) {
      const String &key=f.key[i];if(key!="enabled"&&key!="host"&&key!="port"&&key!="tls"&&key!="username"&&key!="password"&&key!="clear_password"&&key!="topic_prefix"&&key!="interval_s"&&key!="ca_cert")return fail(r,"Неизвестный параметр MQTT");
    }
    String v;uint32_t n;
    if(f.get("enabled",v)){if(v!="true"&&v!="false")return fail(r,"Некорректное включение MQTT");c->enabled=v=="true";}
    if(f.get("tls",v)){if(v!="true"&&v!="false")return fail(r,"Некорректный режим TLS");c->tls=v=="true";}
    if(f.get("port",v)){if(!unsignedNumber(v,n)||!n||n>65535)return fail(r,"Порт от 1 до 65535");c->port=n;}
    if(f.get("interval_s",v)){if(!unsignedNumber(v,n)||n<5||n>3600)return fail(r,"Интервал от 5 до 3600 секунд");c->interval=n;}
    auto copyField=[&](const char *key,char *target,size_t capacity)->bool {if(!f.get(key,v))return true;if(v.length()>=capacity)return false;memcpy(target,v.c_str(),v.length()+1);return true;};
    if(!copyField("host",c->host,sizeof(c->host))||!copyField("username",c->username,sizeof(c->username))||!copyField("topic_prefix",c->prefix,sizeof(c->prefix))||!copyField("ca_cert",c->ca,sizeof(c->ca)))return fail(r,"Слишком длинное значение MQTT");
    bool clear=false;if(f.get("clear_password",v)){if(v!="true"&&v!="false")return fail(r,"Некорректное удаление пароля");clear=v=="true";}
    if(clear)air_mqtt::wipe(c->password,sizeof(c->password));
    if(f.get("password",v)&&v.length()) {
      if(clear)return fail(r,"Выберите новый пароль или удаление пароля");
      if(v.length()>=sizeof(c->password))return fail(r,"Пароль до 127 байт");
      air_mqtt::wipe(c->password,sizeof(c->password));
      memcpy(c->password,v.c_str(),v.length()+1);for(size_t i=0;i<v.length();++i)v.setCharAt(i,0);
    }
    if(!air_mqtt::valid(*c))return fail(r,"Проверьте адрес сервера, логин и тему MQTT. Адрес без протокола и пути; тема без + и #");
    if(!air_mqtt::Service::certificateValid(c->ca))return fail(r,"Некорректный CA-сертификат PEM");
    if(!s.mqtt_.save(*c))return fail(r,"Не удалось сохранить MQTT","503 Service Unavailable");
    return json(r,"{\"ok\":true}");
  }
  static String languageFields(ui_language::Choice language) {
    return String("\"language\":\"")+ui_language::code(language)+
           "\",\"language_set\":"+(language==ui_language::Choice::Unset ? "false" : "true");
  }
  bool saveLanguage(ui_language::Choice language) {
    Preferences p;
    if (!p.begin("monitor", false)) return false;
    const bool saved = ui_language::persist(p, language);
    p.end();
    if (saved) {
      portENTER_CRITICAL(&stateMux_);
      display_.language = language;
      portEXIT_CRITICAL(&stateMux_);
    }
    return saved;
  }
  static esp_err_t languageHandler(httpd_req_t *r) {
    auto &s=self(r);
    if (!s.allowed(r,true)) return ESP_OK;
    Form f;
    if (!bodyForm(r,f)) return ESP_OK;
    String value;
    if (f.count!=1 || !f.get("language",value) ||
        ui_language::parse(value.c_str())==ui_language::Choice::Unset)
      return fail(r,"Выберите русский или английский язык");
    const auto choice=ui_language::parse(value.c_str());
    if (!s.saveLanguage(choice)) return fail(r,"Не удалось сохранить язык","503 Service Unavailable");
    return json(r,String("{\"ok\":true,\"language\":\"")+ui_language::code(choice)+"\"}");
  }
  static esp_err_t settingsHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,r->method==HTTP_POST))return ESP_OK;
    if(r->method==HTTP_GET){DisplayState d=s.displayState();char name[33],hostname[64];int offset;portENTER_CRITICAL(&s.stateMux_);strlcpy(name,s.name_,sizeof(name));strlcpy(hostname,s.hostname_,sizeof(hostname));offset=s.offsetMin_;portEXIT_CRITICAL(&s.stateMux_);return json(r,"{"+languageFields(d.language)+",\"hostname\":"+quote(hostname)+",\"local_url\":"+quote(localUrl(s.networkState().hostname).c_str())+",\"name\":"+quote(name)+",\"brightness\":"+String(d.brightness)+",\"auto_min_brightness\":"+String(d.autoMinBrightness)+",\"pressure_unit\":"+quote(d.pressureMmhg?"mmhg":"hpa")+",\"pressure_reference\":"+quote(pressure_reference::name(d.pressure))+",\"pressure_altitude_m\":"+String(d.pressure.altitudeM,1)+",\"brightness_available\":"+String(s.displayBrightnessAvailable_?"true":"false")+",\"screen_on\":"+(d.on?"true":"false")+",\"utc_offset_min\":"+String(offset)+",\"auto_available\":"+String(s.displayAutoAvailable_?"true":"false")+",\"auto_brightness\":"+String(d.autoBrightness?"true":"false")+",\"gesture_screen\":"+String(d.gestureScreen?"true":"false")+",\"distance_mode\":"+String(d.distanceMode)+",\"gesture_brightness\":"+String(d.gestureBrightness?"true":"false")+"}");}
    Form f;if(!bodyForm(r,f))return ESP_OK;String value;DisplayState d=s.displayState();char name[33],hostname[64];int offset;bool hostnameChanged=false;
    const bool hasLanguage=f.get("language",value);
    if (hasLanguage) {
      d.language=ui_language::parse(value.c_str());
      if (d.language==ui_language::Choice::Unset) return fail(r,"Выберите русский или английский язык");
    }
    portENTER_CRITICAL(&s.stateMux_);strlcpy(name,s.name_,sizeof(name));strlcpy(hostname,s.hostname_,sizeof(hostname));offset=s.offsetMin_;portEXIT_CRITICAL(&s.stateMux_);
    if(f.get("hostname",value)) {
      char normalized[64];if(!network_setup::normalizeHostname(value.c_str(),normalized,sizeof(normalized)))return fail(r,"Адрес: 1–31 латинские буквы, цифры и дефис; без .local");
      hostnameChanged=strcmp(hostname,normalized)!=0;strlcpy(hostname,normalized,sizeof(hostname));
      if(hostnameChanged && s.networkState().connected) {
        const IPAddress existing=MDNS.queryHost(hostname,750);
        if(existing!=IPAddress() && existing!=WiFi.localIP())return fail(r,"Этот адрес уже занят в домашней сети","409 Conflict");
      }
    }
    if(f.get("name",value)){value.trim();if(!value.length()||value.length()>32||!cleanText(value))return fail(r,"Имя: от 1 до 32 байт");strlcpy(name,value.c_str(),sizeof(name));}
    if(f.get("brightness",value)){uint32_t n;if(!unsignedNumber(value,n)||n<1||n>100)return fail(r,"Яркость: 1–100");d.brightness=n;}
    if(f.get("auto_min_brightness",value)){uint32_t n;if(!unsignedNumber(value,n)||n<1||n>100)return fail(r,"Минимум: 1–100");d.autoMinBrightness=n;}
    const bool hasScreen=f.get("screen_on",value);
    if(hasScreen){if(value=="true"||value=="1")d.on=true;else if(value=="false"||value=="0")d.on=false;else return fail(r,"Неверное состояние экрана");}
    if(f.get("auto_brightness",value)||f.get("gesture_screen",value)||f.get("gesture_brightness",value))return fail(r,"Обновите страницу и выберите режим дальномера");
    if(f.get("distance_mode",value)){uint32_t mode;if(!unsignedNumber(value,mode)||mode<1||mode>4)return fail(r,"Режим: 1–4");d.distanceMode=uint8_t(mode);}
    deriveDisplayMode(d);
    if(f.get("pressure_unit",value)){if(value=="hpa")d.pressureMmhg=false;else if(value=="mmhg")d.pressureMmhg=true;else return fail(r,"Единицы давления: hpa или mmhg");}
    if(f.get("pressure_reference",value)){if(value=="station")d.pressure.seaLevel=0;else if(value=="sea_level")d.pressure.seaLevel=1;else return fail(r,"Давление: station или sea_level");}
    if(f.get("pressure_altitude_m",value)&&!pressure_reference::parseAltitude(value.c_str(),d.pressure.altitudeM))return fail(r,"Высота: от -500 до 5000 м, один знак после точки");
    if(f.get("utc_offset_min",value)){bool neg=value.startsWith("-");uint32_t n;if(!unsignedNumber(neg?value.substring(1):value,n)||n>840)return fail(r,"Неверный часовой пояс");offset=neg?-int(n):int(n);}
    Preferences p;if(!p.begin("monitor",false))return fail(r,"Не удалось сохранить настройки","503 Service Unavailable");
    bool ok=p.putString("name",name)>0 && (!hasScreen||p.putBool("screen",d.on)>0) && p.putBool("pressure_mmhg",d.pressureMmhg)>0 && p.putShort("utc_offset",offset)>0;
    pressure_reference::Config verifiedPressure;
    ok=ok&&p.putBytes("pressure_cfg",&d.pressure,sizeof(d.pressure))==sizeof(d.pressure)&&
      p.getBytesLength("pressure_cfg")==sizeof(d.pressure)&&
      p.getBytes("pressure_cfg",&verifiedPressure,sizeof(verifiedPressure))==sizeof(verifiedPressure)&&
      memcmp(&d.pressure,&verifiedPressure,sizeof(verifiedPressure))==0;
    DisplayConfig config;config.mode=d.distanceMode;config.brightness=d.brightness;config.autoMinBrightness=d.autoMinBrightness;DisplayConfig verified;
    ok=ok&&p.putBytes("display_cfg",&config,sizeof(config))==sizeof(config)&&p.getBytesLength("display_cfg")==sizeof(config)&&
      p.getBytes("display_cfg",&verified,sizeof(verified))==sizeof(verified)&&memcmp(&config,&verified,sizeof(config))==0;
    if(ok && hostnameChanged) {char check[64]{};ok=p.putString("hostname",hostname)>0 && p.getString("hostname",check,sizeof(check))>0 && strcmp(hostname,check)==0;}
    if (ok && hasLanguage) ok=ui_language::persist(p,d.language);
    p.end();
    if(!ok)return fail(r,"Ошибка записи настроек","503 Service Unavailable");
    portENTER_CRITICAL(&s.stateMux_);if(!hasScreen)d.on=s.display_.on;d.revision=s.display_.revision+1;s.display_=d;s.offsetMin_=offset;strlcpy(s.name_,name,sizeof(s.name_));strlcpy(s.hostname_,hostname,sizeof(s.hostname_));portEXIT_CRITICAL(&s.stateMux_);
    const String response="{\"ok\":true,\"local_url\":"+quote(localUrl(hostname).c_str())+",\"network_restart\":"+(hostnameChanged?"true":"false")+"}";
    const esp_err_t sent=json(r,response);
    if(hostnameChanged){const uint32_t at=uptime()+2;portENTER_CRITICAL(&s.stateMux_);s.networkRestartAt_=at;portEXIT_CRITICAL(&s.stateMux_);}
    return sent;
  }
  static esp_err_t timeHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,true))return ESP_OK;Form f;if(!bodyForm(r,f))return ESP_OK;String value;uint32_t t;
    if(!f.get("epoch",value)||!unsignedNumber(value,t)||t<1704067200UL||t>=4102444800UL)return fail(r,"Неверная дата");
    timeval tv{time_t(t),0};if(settimeofday(&tv,nullptr)!=0)return fail(r,"Не удалось установить время");return json(r,"{\"ok\":true}");
  }
  static esp_err_t setupHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,true))return ESP_OK;Form f;if(!bodyForm(r,f))return ESP_OK;
    String action;const bool supplied=f.get("action",action);
    if(supplied && action!="start" && action!="close")return fail(r,"Неизвестное действие");
    if(!s.requestSetup(action=="close"))return fail(r,"Прибор занят, повторите","503 Service Unavailable");
    return json(r,"{\"ok\":true}");
  }
  static esp_err_t wifiHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,true))return ESP_OK;Form f;if(!bodyForm(r,f))return ESP_OK;String ssid,password;
    if(!f.get("ssid",ssid)||!ssid.length()||ssid.length()>32||!cleanText(ssid))return fail(r,"Укажите имя сети до 32 байт");
    f.get("password",password);
    if(password.length()>63||(password.length()>0&&password.length()<8)||!cleanText(password))return fail(r,"Пароль: 8–63 символа, либо пустой для открытой сети");
    String language;
    if (f.get("language",language)) {
      const auto choice=ui_language::parse(language.c_str());
      if (choice==ui_language::Choice::Unset) return fail(r,"Выберите русский или английский язык");
      if (!s.saveLanguage(choice)) return fail(r,"Не удалось сохранить язык","503 Service Unavailable");
    }
    if(!s.configureWifi(ssid.c_str(),password.c_str()))return fail(r,"Прибор занят, повторите","503 Service Unavailable");
    return json(r,"{\"ok\":true,\"connecting\":true}");
  }
  static esp_err_t scanHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r))return ESP_OK;ScanRow rows[20];bool scanning;unsigned count;uint32_t scanned;
    portENTER_CRITICAL(&s.stateMux_);memcpy(rows,s.scanRows_,sizeof(rows));count=s.scanCount_;scanning=s.scanning_;scanned=s.lastScan_;portEXIT_CRITICAL(&s.stateMux_);
    if(!scanning && (!scanned || uptime()-scanned>30)){Command c{};c.kind=Command::Scan;if(xQueueSend(s.commandQueue_,&c,0)==pdTRUE)scanning=true;}
    String out="{\"scanning\":"+String(scanning?"true":"false")+",\"networks\":[";
    for(unsigned i=0;i<count;++i){if(i)out+=',';out+="{\"ssid\":"+quote(rows[i].ssid)+",\"rssi\":"+String(rows[i].rssi)+",\"secure\":"+(rows[i].secure?"true":"false")+"}";}out+="]}";return json(r,out);
  }
  static esp_err_t resetTrendHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r,true))return ESP_OK;
    if(!epoch())return fail(r,"Сначала установите время прибора","409 Conflict");
    Command c{};c.kind=Command::ResetTrend;
    if(xQueueSend(s.commandQueue_,&c,0)!=pdTRUE)return fail(r,"Прибор занят","503 Service Unavailable");return json(r,"{\"ok\":true}");
  }

  struct Range {uint32_t from=0,to=0,max=600;bool explicitRange=false,all=false;};
  static bool range(httpd_req_t *r,Range &range) {
    size_t len=httpd_req_get_url_query_len(r);if(len>160){fail(r,"Слишком длинные параметры");return false;}
    if(len) {char query[161];httpd_req_get_url_query_str(r,query,sizeof(query));Form f;if(!parseForm(query,f)){fail(r,"Неверный интервал");return false;}String v;if(f.get("all",v)){if(v!="1"){fail(r,"Неверный режим выгрузки");return false;}range.all=true;}if(f.get("from",v)){range.explicitRange=true;if(!unsignedNumber(v,range.from)){fail(r,"Неверное начало");return false;}}if(f.get("to",v)){range.explicitRange=true;if(!unsignedNumber(v,range.to)){fail(r,"Неверный конец");return false;}}if(f.get("max",v)&&(!unsignedNumber(v,range.max)||range.max<10||range.max>600)){fail(r,"Число точек: 10–600");return false;}}
    if(!range.to)range.to=epoch();if(!range.from && range.to)range.from=range.to-86400;
    if(range.to<range.from || range.to-range.from>604800){fail(r,"Интервал должен быть не больше 7 суток");return false;}return true;
  }
  using Bucket = HistoryBucket;
  static esp_err_t historyHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r))return ESP_OK;Range q;if(!range(r,q))return ESP_OK;
    if(!s.storageReady_)return fail(r,s.storageError_,"503 Service Unavailable");
    // Bound the seven-series query to the previous dashboard's RAM budget.
    const uint32_t queryMax=std::min(q.max,uint32_t(400));
    uint32_t step=std::max(uint32_t(60),uint32_t((q.to-q.from+queryMax-1)/queryMax));step=((step+59)/60)*60;
    size_t size=(q.to>q.from)?((q.to-q.from)/step+1):1;size=std::min(size,size_t(queryMax));
    Bucket *b=new(std::nothrow) Bucket[size];if(!b)return fail(r,"Недостаточно памяти","503 Service Unavailable");
    struct Context {Bucket *b;size_t size;uint32_t from,to,step,lastEpoch=0,lastSession=0,lastSequence=0;bool previous=false;unsigned visited=0;} c{b,size,q.from,q.to,step};
    xSemaphoreTake(s.historyMutex_,portMAX_DELAY);
    bool ok=s.history_.visit([](const HistoryRecord &v,void *p)->bool {
      auto &c=*static_cast<Context*>(p);if((++c.visited&63)==0)vTaskDelay(1);if(!(v.flags&FLAG_TIME)||v.epoch<c.from||v.epoch>c.to)return true;
      size_t i=(v.epoch-c.from)/c.step;if(i>=c.size)i=c.size-1;auto &b=c.b[i];
      bool gap=c.previous&&(v.session!=c.lastSession||v.epoch<=c.lastEpoch||v.epoch-c.lastEpoch>90||v.sequence!=c.lastSequence+1);
      b.add(v,gap);
      c.previous=true;c.lastEpoch=v.epoch;c.lastSession=v.session;c.lastSequence=v.sequence;return true;
    },&c);
    size_t unsynced=s.history_.unsyncedCount();xSemaphoreGive(s.historyMutex_);
    if(!ok){delete[]b;return fail(r,"Не удалось прочитать историю","503 Service Unavailable");}
    commonHeaders(r);httpd_resp_set_type(r,"application/json; charset=utf-8");
    String start="{\"interval_s\":60,\"illuminance_interval_s\":1800,\"effective_interval_s\":"+String(step)+",\"unsynced_count\":"+String(unsigned(unsynced))+",\"points\":[";
    esp_err_t sent=httpd_resp_send_chunk(r,start.c_str(),start.length());bool comma=false;
    for(size_t i=0;i<size && sent==ESP_OK;++i) {
      if(!b[i].seen)continue;
      String out=comma?",":"";comma=true;
      out+="{\"t\":"+String(b[i].t)+",\"u\":"+String(b[i].uptime)+",\"session\":"+String(b[i].session)+
        ",\"co2\":"+num(b[i].mean(0),b[i].valid(0),0)+",\"temperature\":"+num(b[i].mean(1),b[i].valid(1))+
        ",\"humidity\":"+num(b[i].mean(2),b[i].valid(2))+",\"pressure\":"+num(b[i].mean(3),b[i].valid(3))+
        ",\"voc_index\":"+num(b[i].mean(4),b[i].valid(4),1)+",\"nox_index\":"+num(b[i].mean(5),b[i].valid(5),1)+
        ",\"illuminance_lux\":"+num(b[i].mean(6),b[i].valid(6),1)+",\"illuminance_t\":"+(b[i].valid(6)?String(b[i].lightEpoch):String("null"))+
        ",\"illuminance_expected\":"+(b[i].lightExpected?"true":"false")+",\"illuminance_gap\":"+(b[i].lightGap?"true":"false")+
        ",\"flags\":"+String(b[i].validFlags())+",\"gap_before\":"+(b[i].gap?"true":"false")+"}";
      sent=httpd_resp_send_chunk(r,out.c_str(),out.length());
      if((i&15)==15)vTaskDelay(1);
    }
    delete[]b;if(sent==ESP_OK)sent=httpd_resp_send_chunk(r,"]}",2);if(sent==ESP_OK)sent=httpd_resp_send_chunk(r,nullptr,0);return sent;
  }
  static esp_err_t csvHandler(httpd_req_t *r) {
    auto &s=self(r);if(!s.allowed(r))return ESP_OK;Range q;if(!range(r,q))return ESP_OK;
    if(!s.storageReady_)return fail(r,s.storageError_,"503 Service Unavailable");
    struct EndContext { uint32_t end=0; unsigned visited=0; } end;
    xSemaphoreTake(s.historyMutex_,portMAX_DELAY);
    bool scanned=s.history_.visit([](const HistoryRecord &v,void *p)->bool {
      auto &c=*static_cast<EndContext*>(p);c.end=v.sequence+1;if((++c.visited&63)==0)vTaskDelay(1);return true;
    },&end);
    xSemaphoreGive(s.historyMutex_);
    if(!scanned)return fail(r,"Не удалось прочитать историю","503 Service Unavailable");
    HistoryRecord *records=new(std::nothrow) HistoryRecord[128];
    if(!records)return fail(r,"Недостаточно памяти","503 Service Unavailable");
    commonHeaders(r);httpd_resp_set_type(r,"text/csv; charset=utf-8");httpd_resp_set_hdr(r,"Content-Disposition","attachment; filename=ht501-history.csv");
    const char *head="epoch_utc,session,uptime_s,co2_ppm,temperature_c,humidity_pct,pressure_hpa,pressure_mmhg,flags,voc_index,nox_index,illuminance_lux\r\n";
    esp_err_t sent=httpd_resp_send_chunk(r,head,strlen(head));
    uint32_t next=0;String buffer;buffer.reserve(1200);
    while(next<end.end && sent==ESP_OK) {
      struct Page {HistoryRecord *records;uint32_t end;size_t count=0;} page{records,end.end};
      xSemaphoreTake(s.historyMutex_,portMAX_DELAY);
      bool ok=s.history_.visitFrom(next,[](const HistoryRecord &v,void *p)->bool {
        auto &c=*static_cast<Page*>(p);if(v.sequence>=c.end)return false;c.records[c.count++]=v;return c.count<128;
      },&page);
      xSemaphoreGive(s.historyMutex_);
      if(!ok){sent=ESP_FAIL;break;}
      if(!page.count)break;
      next=records[page.count-1].sequence+1;
      for(size_t i=0;i<page.count && sent==ESP_OK;++i) {
        const auto &v=records[i];bool timed=v.flags&FLAG_TIME;
        if(!q.all){if(timed&&(v.epoch<q.from||v.epoch>q.to))continue;if(!timed&&q.explicitRange)continue;}
        String line=timed?String(v.epoch):String();line+=","+String(v.session)+","+String(v.uptimeSec)+",";
        if(v.flags&FLAG_CO2)line+=String(v.co2);line+=',';if(v.flags&FLAG_TEMP)line+=String(v.tempCenti/100.0,2);line+=',';if(v.flags&FLAG_RH)line+=String(v.rhCenti/100.0,2);line+=',';if(v.flags&FLAG_PRESSURE)line+=String(v.pressurePa/100.0,2);line+=',';if(v.flags&FLAG_PRESSURE)line+=String(v.pressurePa/133.322387415,2);line+=","+String(v.flags)+",";
        if(v.flags&FLAG_VOC)line+=String(v.vocIndex);line+=',';
        if(v.flags&FLAG_NOX)line+=String(v.noxIndex);line+=',';
        if(v.flags&FLAG_LIGHT)line+=String(v.illuminanceDeciLux/10.0,1);line+="\r\n";
        buffer+=line;
        if(buffer.length()>=1024){sent=httpd_resp_send_chunk(r,buffer.c_str(),buffer.length());buffer="";vTaskDelay(1);}
      }
      vTaskDelay(1);
    }
    delete[]records;
    if(sent==ESP_OK && buffer.length())sent=httpd_resp_send_chunk(r,buffer.c_str(),buffer.length());
    if(sent==ESP_OK)sent=httpd_resp_send_chunk(r,nullptr,0);
    return sent;
  }
};
} // namespace monitor
