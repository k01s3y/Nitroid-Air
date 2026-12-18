#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <memory>
#include <algorithm>
#include <time.h>
#include <mbedtls/x509_crt.h>
#include "src/mqtt/PubSubClient.h"
#include "MqttConfig.h"
#include "MqttRootCa.h"

namespace air_mqtt {
struct Status {
  char state[24]="disabled", detail[100]{};
  bool connected=false;
  uint32_t lastPublishMs=0, count=0;
};
class Service {
 public:
  using Payload=String (*)(void *);
  bool begin(const char *id, Payload payload, void *owner) {
    snprintf(clientId_,sizeof(clientId_),"nitroid-air-%s",id);
    snprintf(config_.prefix,sizeof(config_.prefix),"nitroid-air/%s",id);
    mutex_=xSemaphoreCreateMutex();if(!mutex_)return false;
    auto saved=std::unique_ptr<Config>(new(std::nothrow) Config);
    Preferences p;
    if(saved&&p.begin("monitor",true)) {
      if(p.getBytesLength("mqtt_cfg")==sizeof(Config)&&p.getBytes("mqtt_cfg",saved.get(),sizeof(Config))==sizeof(Config)&&valid(*saved))config_=*saved;
      p.end();wipe(saved.get(),sizeof(Config));
    }
    payload_=payload;owner_=owner;
    available_=xTaskCreate(entry,"mqtt",8192,this,1,&task_)==pdPASS;
    return available_;
  }
  bool snapshot(Config &c,Status &s) {
    if(!mutex_||xSemaphoreTake(mutex_,pdMS_TO_TICKS(100))!=pdTRUE)return false;
    c=config_;s=status_;xSemaphoreGive(mutex_);return true;
  }
  static bool certificateValid(const char *pem) {
    if(!pem[0])return true;
    if(!strstr(pem,"-----BEGIN CERTIFICATE-----")||strstr(pem,"PRIVATE KEY"))return false;
    mbedtls_x509_crt cert;mbedtls_x509_crt_init(&cert);
    const int result=mbedtls_x509_crt_parse(&cert,reinterpret_cast<const unsigned char*>(pem),strlen(pem)+1);
    mbedtls_x509_crt_free(&cert);return result==0;
  }
  bool save(const Config &c) {
    if(!available_||!valid(c))return false;
    if(xSemaphoreTake(mutex_,pdMS_TO_TICKS(100))!=pdTRUE)return false;
    // One blob is one atomic NVS update, including password and trust anchor.
    Preferences p;bool ok=false;
    if(p.begin("monitor",false)){ok=p.putBytes("mqtt_cfg",&c,sizeof(c))==sizeof(c);p.end();}
    if(ok){config_=c;++revision_;strlcpy(status_.state,"applying",sizeof(status_.state));status_.detail[0]=0;}
    xSemaphoreGive(mutex_);return ok;
  }
 private:
  Config config_, active_;
  Status status_;
  SemaphoreHandle_t mutex_=nullptr;
  TaskHandle_t task_=nullptr;
  uint32_t revision_=1;
  bool available_=false;
  Payload payload_=nullptr;void *owner_=nullptr;
  char clientId_[32]{};
  static void entry(void *p){static_cast<Service*>(p)->run();}
  static uint64_t dateNumber(int y,int m,int d,int h,int min,int sec) {
    return (((((uint64_t(y)*100+m)*100+d)*100+h)*100+min)*100+sec);
  }
  static bool datesValid(const mbedtls_x509_crt *cert,uint64_t now) {
    if(!cert)return false;
    for(;cert;cert=cert->next) {
      const auto &a=cert->valid_from;const auto &b=cert->valid_to;
      if(now<dateNumber(a.year,a.mon,a.day,a.hour,a.min,a.sec)||
         now>dateNumber(b.year,b.mon,b.day,b.hour,b.min,b.sec))return false;
    }
    return true;
  }
  static bool peerDatesValid(NetworkClientSecure &client,const char *ca) {
    // Arduino's prebuilt ESP32 SDK has MBEDTLS_HAVE_TIME_DATE disabled.
    // Validate the chain's dates ourselves BEFORE sending MQTT credentials.
    const time_t seconds=time(nullptr);struct tm utc{};
    if(seconds<1700000000||!gmtime_r(&seconds,&utc))return false;
    const uint64_t now=dateNumber(utc.tm_year+1900,utc.tm_mon+1,utc.tm_mday,utc.tm_hour,utc.tm_min,utc.tm_sec);
    if(!datesValid(client.getPeerCertificate(),now))return false;
    mbedtls_x509_crt root;mbedtls_x509_crt_init(&root);
    const bool ok=mbedtls_x509_crt_parse(&root,reinterpret_cast<const unsigned char*>(ca),strlen(ca)+1)==0&&datesValid(&root,now);
    mbedtls_x509_crt_free(&root);return ok;
  }
  void state(const char *name,const char *detail="",bool connected=false,bool sent=false) {
    xSemaphoreTake(mutex_,portMAX_DELAY);
    strlcpy(status_.state,name,sizeof(status_.state));strlcpy(status_.detail,detail,sizeof(status_.detail));status_.connected=connected;
    if(sent){status_.lastPublishMs=millis();++status_.count;}
    xSemaphoreGive(mutex_);
  }
  void run() {
    // All DNS/TCP/TLS/MQTT calls live here, never in the UART/I2C or storage task.
    NetworkClient tcp;NetworkClientSecure tls;PubSubClient mqtt(tcp);
    tcp.setConnectionTimeout(3000);tcp.setTimeout(3000);
    tls.setTimeout(3000);tls.setHandshakeTimeout(5);
    mqtt.setKeepAlive(30);mqtt.setSocketTimeout(3);
    while(!mqtt.setBufferSize(2048)){state("error","Недостаточно памяти MQTT");vTaskDelay(pdMS_TO_TICKS(5000));}
    uint32_t revision=0,nextAttempt=0,lastSent=0,backoff=5000;
    char telemetryTopic[112]{},availabilityTopic[112]{};
    for(;;) {
      bool changed=false;
      xSemaphoreTake(mutex_,portMAX_DELAY);
      changed=revision!=revision_;
      xSemaphoreGive(mutex_);
      if(changed) {
        if(mqtt.connected())mqtt.publish(availabilityTopic,"offline",true);
        mqtt.disconnect();tcp.stop();tls.stop();
        xSemaphoreTake(mutex_,portMAX_DELAY);active_=config_;revision=revision_;xSemaphoreGive(mutex_);
        snprintf(telemetryTopic,sizeof(telemetryTopic),"%s/state",active_.prefix);
        snprintf(availabilityTopic,sizeof(availabilityTopic),"%s/availability",active_.prefix);
        mqtt.setClient(active_.tls?static_cast<Client&>(tls):static_cast<Client&>(tcp));
        mqtt.setServer(active_.host,active_.port);
        tls.setCACert(active_.ca[0]?active_.ca:ROOT_CA);
        nextAttempt=0;backoff=5000;lastSent=0;
      }
      if(!active_.enabled)state("disabled");
      else if(WiFi.status()!=WL_CONNECTED) {
        tcp.stop();tls.stop();state("waiting_wifi");nextAttempt=0;
      } else if(active_.tls&&time(nullptr)<1700000000)state("waiting_clock","Для проверки сертификата нужны часы");
      else if(!mqtt.connected()) {
        if(!nextAttempt||int32_t(millis()-nextAttempt)>=0) {
          state("connecting");
          // Preconnect with explicit transport timeout; PubSubClient then reuses it.
          bool transport=active_.tls?tls.connect(active_.host,active_.port,3000):tcp.connect(active_.host,active_.port,3000);
          if(transport&&active_.tls&&!peerDatesValid(tls,active_.ca[0]?active_.ca:ROOT_CA)){tls.stop();transport=false;}
          bool connected=transport&&mqtt.connect(clientId_,active_.username[0]?active_.username:nullptr,active_.username[0]?active_.password:nullptr,availabilityTopic,1,true,"offline");
          if(connected&&mqtt.publish(availabilityTopic,"online",true)) {
            state("connected","",true);backoff=5000;lastSent=millis()-uint32_t(active_.interval)*1000;
          } else {
            const int error=mqtt.state();tcp.stop();tls.stop();
            state("error",!transport?(active_.tls?"Не удалось подключиться: сеть или TLS-сертификат":"Не удалось подключиться к серверу"):
              (error==4||error==5?"Сервер отклонил логин или пароль":"Сервер отклонил MQTT или не ответил"));
            nextAttempt=millis()+backoff;backoff=std::min(uint32_t(60000),backoff*2);
          }
        }
      } else {
        if(!mqtt.loop()){state("error","Соединение прервано");nextAttempt=millis()+5000;}
        else if(uint32_t(millis()-lastSent)>=uint32_t(active_.interval)*1000) {
          String payload=payload_(owner_);
          if(payload.endsWith("}")){payload.remove(payload.length()-1);payload+=",\"interval_s\":"+String(active_.interval)+"}";}
          if(payload.length()&&mqtt.publish(telemetryTopic,payload.c_str(),true)) {lastSent=millis();state("connected","",true,true);}
          else {tcp.stop();tls.stop();state("error","Не удалось отправить показания");nextAttempt=millis()+5000;}
        }
      }
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
};
}
