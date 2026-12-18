#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace air_mqtt {
struct Config {
  uint8_t version=1, enabled=0, tls=1, reserved=0;
  uint16_t port=8883, interval=30;
  char host[128]{}, username[64]{}, password[128]{}, prefix[96]{};
  char ca[4096]{};
};
inline bool terminated(const char *s,size_t n) { return memchr(s,0,n)!=nullptr; }
inline bool clean(const char *s) {
  for(;*s;++s)if(uint8_t(*s)<32 || uint8_t(*s)==127)return false;
  return true;
}
inline bool hostValid(const char *s) {
  const size_t n=strlen(s);if(!n||n>127)return false;
  size_t label=0;
  for(size_t i=0;i<n;++i) {
    char c=s[i];
    if(c=='.'){if(!label||s[i-1]=='-')return false;label=0;continue;}
    if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'))return false;
    if((!label&&c=='-')||++label>63)return false;
  }
  return label && s[n-1]!='-';
}
inline bool prefixValid(const char *s) {
  const size_t n=strlen(s);if(!n||n>95||s[0]=='/'||s[n-1]=='/')return false;
  for(size_t i=0;i<n;++i) {
    char c=s[i];
    if(c=='/'&&i&&s[i-1]=='/')return false;
    if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='/'))return false;
  }
  return true;
}
inline bool valid(const Config &c) {
  return c.version==1&&c.enabled<=1&&c.tls<=1&&c.port&&c.interval>=5&&c.interval<=3600&&
    terminated(c.host,sizeof(c.host))&&terminated(c.username,sizeof(c.username))&&
    terminated(c.password,sizeof(c.password))&&terminated(c.prefix,sizeof(c.prefix))&&terminated(c.ca,sizeof(c.ca))&&
    (!c.host[0]?!c.enabled:hostValid(c.host))&&clean(c.username)&&clean(c.password)&&
    (!c.password[0]||c.username[0])&&prefixValid(c.prefix);
}
inline void wipe(void *data,size_t size) {volatile uint8_t *p=static_cast<volatile uint8_t*>(data);while(size--)*p++=0;}
}
