#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace network_setup {
// DNS label, not a URL. Keep display names and network names independent.
inline bool normalizeHostname(const char *input, char *out, size_t capacity) {
  if (!input || !out || capacity < 2) return false;
  while (*input == ' ' || *input == '\t') ++input;
  size_t len = strlen(input);
  while (len && (input[len-1] == ' ' || input[len-1] == '\t')) --len;
  if (!len || len > 31 || len >= capacity) return false;
  bool letter = false;
  for (size_t i=0; i<len; ++i) {
    char c=input[i]; if (c>='A' && c<='Z') c+=32;
    if (c>='a' && c<='z') letter=true;
    else if (!(c>='0' && c<='9') && c!='-') return false;
    if ((i==0 || i==len-1) && c=='-') return false;
    out[i]=c;
  }
  out[len]=0;
  return letter && strcmp(out,"localhost")!=0;
}

// Minimal DNS answer for the isolated setup AP. One ordinary question only;
// never follow compression pointers from untrusted input. A maps to the AP;
// AAAA gets a successful empty answer so phones can fall back to IPv4.
inline size_t dnsReply(uint8_t *data, size_t length, size_t capacity) {
  if (length<17 || length>capacity || (data[2]&0xf8) || data[4] || data[5]!=1 ||
      data[6] || data[7] || data[8] || data[9]) return 0;
  size_t p=12, nameBytes=0;
  while (p<length && data[p]) {
    const uint8_t n=data[p++];
    if (n>63 || p+n>=length || (nameBytes+=n+1)>254) return 0;
    p+=n;
  }
  if (p>=length || ++p+4>length) return 0;
  const uint16_t type=uint16_t(data[p])<<8|data[p+1];
  if (data[p+2] || data[p+3]!=1 || (type!=1 && type!=28)) return 0;
  p+=4;
  if (type==1 && p+16>capacity) return 0;
  data[2]=0x81; data[3]=0x80; data[6]=0; data[7]=type==1?1:0;
  data[8]=data[9]=data[10]=data[11]=0;
  if (type==1) {
    const uint8_t answer[]={0xc0,0x0c,0,1,0,1,0,0,0,0,0,4,192,168,4,1};
    memcpy(data+p,answer,sizeof(answer)); p+=sizeof(answer);
  }
  return p;
}
}
