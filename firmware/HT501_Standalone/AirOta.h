#pragma once

#include <esp_ota_ops.h>
#include <esp_app_format.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>
#include "OtaKey.h"

#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "Nitroid Air OTA requires a rollback-capable bootloader"
#endif

// Keep the signed package independent of the USB/bootloader image layout.
// Only the app goes to flash. All fields in the first 64 bytes are signed.
namespace air_ota {
static constexpr char Version[] = "tft35-ota";
static constexpr uint32_t Build = 1;
static constexpr uint32_t Capacity = 0x190000;
static constexpr char Target[] = "NitroidAir/C3/4M/ST7796/AB1/1/tft35-ota";
struct Header {
  char magic[8];
  uint32_t size, build;
  char version[16];
  uint8_t digest[32], signature[64];
};
static_assert(sizeof(Header)==128 && offsetof(Header,signature)==64,"OTA format");

inline bool headerOk(const Header &h, size_t total) {
  if (memcmp(h.magic,"NITROTA1",8) || h.size<0x10000 || h.size>Capacity ||
      h.size+sizeof(Header)!=total || h.build<Build ||
      memcmp(h.version,"tft35-",6) || !h.version[6] || h.version[15]) return false;
  bool ended=false;
  for (int i=6; i<16; ++i) {
    char ch=h.version[i];
    if (!ch) ended=true;
    else if (ended || !(ch=='-' || (ch>='a'&&ch<='z') || (ch>='0'&&ch<='9'))) return false;
  }
  return true;
}

inline bool authentic(const Header &h) {
  uint8_t hash[32];
  if(mbedtls_sha256(reinterpret_cast<const uint8_t*>(&h),64,hash,0)) return false;
  mbedtls_ecp_group group;
  mbedtls_ecp_point pub;
  mbedtls_mpi r, s;
  mbedtls_ecp_group_init(&group);
  mbedtls_ecp_point_init(&pub);
  mbedtls_mpi_init(&r); mbedtls_mpi_init(&s);
  const bool valid=mbedtls_ecp_group_load(&group,MBEDTLS_ECP_DP_SECP256R1)==0 &&
      mbedtls_ecp_point_read_binary(&group,&pub,nitroidOtaPublicKey,sizeof nitroidOtaPublicKey)==0 &&
      mbedtls_ecp_check_pubkey(&group,&pub)==0 &&
      mbedtls_mpi_read_binary(&r,h.signature,32)==0 &&
      mbedtls_mpi_read_binary(&s,h.signature+32,32)==0 &&
      mbedtls_ecdsa_verify(&group,hash,sizeof(hash),&pub,&r,&s)==0;
  mbedtls_mpi_free(&r); mbedtls_mpi_free(&s);
  mbedtls_ecp_point_free(&pub); mbedtls_ecp_group_free(&group);
  return valid;
}

inline const esp_partition_t *destination() {
  const auto *running=esp_ota_get_running_partition();
  const auto *boot=esp_ota_get_boot_partition();
  const auto *next=esp_ota_get_next_update_partition(nullptr);
  if (!running || !next || !boot || running->address!=boot->address ||
      running->size!=Capacity || next->size!=Capacity || running->address==next->address) return nullptr;
  const uint32_t low=std::min(running->address,next->address);
  const uint32_t high=std::max(running->address,next->address);
  return low==0x10000 && high==0x1a0000 ? next : nullptr;
}

// HTTP and sensor loop have different tasks. The PIN never leaves the TFT.
struct View {
  uint32_t code=0;
  int progress=-1;
  bool active() const { return code!=0 || progress>=0; }
};

class Update {
  portMUX_TYPE mux_=portMUX_INITIALIZER_UNLOCKED;
  View view_;
  uint32_t issued_=0, restart_=0;
  bool checked_=false, ready_=false, issuedOnce_=false;
  void progress(int value) {
    portENTER_CRITICAL(&mux_);
    view_.progress=value;
    portEXIT_CRITICAL(&mux_);
  }
 public:
  void service(bool healthy) {
    const uint32_t now=millis();
    if (!checked_ && now>=5000) {
      const auto *running=esp_ota_get_running_partition();
      esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
      const esp_err_t readState=esp_ota_get_state_partition(running,&state);
      bool valid=healthy && (readState==ESP_OK || readState==ESP_ERR_NOT_FOUND);
      if (readState==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY) {
        valid=healthy && esp_ota_mark_app_valid_cancel_rollback()==ESP_OK;
        if (!valid) esp_ota_mark_app_invalid_rollback_and_reboot();
      } else if (state!=ESP_OTA_IMG_UNDEFINED && state!=ESP_OTA_IMG_VALID) {
        valid=false;
      }
      checked_=true;
      portENTER_CRITICAL(&mux_);
      ready_=valid;
      portEXIT_CRITICAL(&mux_);
    }
    portENTER_CRITICAL(&mux_);
    const uint32_t currentMs=millis();
    if (view_.code && currentMs-issued_>=120000) view_.code=0;
    const bool reset=restart_ && currentMs-restart_>=1300;
    portEXIT_CRITICAL(&mux_);
    if(reset) ESP.restart();
  }
  bool ready() {
    portENTER_CRITICAL(&mux_);
    const bool result=ready_ && view_.progress<0;
    portEXIT_CRITICAL(&mux_);
    return result;
  }
  View view() {
    portENTER_CRITICAL(&mux_);
    View v=view_;
    portEXIT_CRITICAL(&mux_);
    return v;
  }
  bool issue() {
    const uint32_t now=millis();
    // Both operations are serialized by the one HTTP server task.
    if(!ready() || (issuedOnce_ && now-issued_<5000))return false;
    const uint32_t code=100000+(esp_random()%900000);
    portENTER_CRITICAL(&mux_);
    issued_=now;issuedOnce_=true;view_.code=code;
    portEXIT_CRITICAL(&mux_);
    return true;
  }
  bool consume(const String &code) {
    uint32_t entered=0;
    if (code.length()==6) for(char c:code) {
      if(c<'0'||c>'9'){entered=0;break;}
      entered=entered*10+(c-'0');
    }
    const uint32_t now=millis();
    portENTER_CRITICAL(&mux_);
    const bool ok=ready_ && entered && entered==view_.code && now-issued_<120000 && view_.progress<0;
    view_.code=0;
    if(ok)view_.progress=0;
    portEXIT_CRITICAL(&mux_);
    return ok;
  }
  void cancel() { progress(-1); }
  void rebootSoon() {
    const uint32_t now=millis();
    portENTER_CRITICAL(&mux_);
    view_.progress=100;
    restart_=now?now:1;
    portEXIT_CRITICAL(&mux_);
  }
  // A short read is normal on HTTP. Never loop indefinitely after disconnect.
  static bool receive(httpd_req_t *req, uint8_t *dst, size_t bytes, uint32_t started) {
    while(bytes) {
      if(millis()-started>180000)return false;
      int n=httpd_req_recv(req,reinterpret_cast<char*>(dst),bytes);
      if(n<=0)return false;
      dst+=n;bytes-=n;
    }
    return true;
  }
  // No changes to the boot selection here. The caller first flushes history.
  const char *write(httpd_req_t *req,const esp_partition_t *target,Header &h) {
    const uint32_t started=millis();
    if(!receive(req,reinterpret_cast<uint8_t*>(&h),sizeof(h),started) || !headerOk(h,req->content_len))return "image";
    if(!authentic(h))return "signature";
    std::unique_ptr<uint8_t[]> buffer(new(std::nothrow) uint8_t[2048]);
    if(!buffer)return "busy";
    if(!receive(req,buffer.get(),2048,started))return "write";
    if(buffer[0]!=0xe9 || buffer[12]!=5 || buffer[13] || buffer[23]!=1)return "image";
    esp_ota_handle_t handle;
    if(esp_ota_begin(target,OTA_WITH_SEQUENTIAL_WRITES,&handle)!=ESP_OK)return "write";
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    uint8_t hash[32];
    bool ok=mbedtls_sha256_starts(&ctx,0)==0;
    uint32_t done=0;
    while(ok && done<h.size) {
      const size_t n=std::min<uint32_t>(2048,h.size-done);
      ok=(!done || receive(req,buffer.get(),n,started)) &&
          !mbedtls_sha256_update(&ctx,buffer.get(),n) && esp_ota_write(handle,buffer.get(),n)==ESP_OK;
      if(ok){done+=n;progress(int(done*99/h.size));}
    }
    ok=ok && !mbedtls_sha256_finish(&ctx,hash);
    mbedtls_sha256_free(&ctx);
    if(!ok || memcmp(hash,h.digest,sizeof hash)) {
      esp_ota_abort(handle);
      return ok ? "image" : "write";
    }
    if(esp_ota_end(handle)!=ESP_OK)return "image";
    return nullptr;
  }
};
} // namespace air_ota
