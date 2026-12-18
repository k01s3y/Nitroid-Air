#pragma once
#include "HistoryRecord.h"
#include <math.h>

namespace monitor {
// Integer sums preserve the on-disk resolution and keep the seven-series HTTP
// query small enough for a C3 while TLS is connected. At most 10080 records.
struct HistoryBucket {
  int32_t sum[6]{};
  uint64_t lightSumDeci = 0;
  uint16_t count[7]{};
  uint32_t session=0, uptime=0, t=0, lightEpoch=0;
  uint8_t flags=0, invalidMask=0;
  bool gap=false, seen=false, lightExpected=false, lightGap=false;

  static uint8_t mask(unsigned i) {
    const uint8_t bits[]={FLAG_CO2,FLAG_TEMP,FLAG_RH,FLAG_PRESSURE,FLAG_VOC,FLAG_NOX,FLAG_LIGHT};
    return i<7 ? bits[i] : 0;
  }
  void add(const HistoryRecord &r, bool discontinuity) {
    if(seen && session!=r.session) { *this=HistoryBucket{}; gap=true; lightGap=true; }
    gap|=discontinuity; lightGap|=discontinuity;
    seen=true;session=r.session;uptime=r.uptimeSec;t=r.epoch;flags|=r.flags;
    const int32_t values[]={r.co2,r.tempCenti,r.rhCenti,int32_t(r.pressurePa),r.vocIndex,r.noxIndex};
    const bool sane[]={r.co2<=10000,r.tempCenti>=-4000&&r.tempCenti<=12500,
      r.rhCenti<=10000,r.pressurePa>=30000&&r.pressurePa<=110000,
      r.vocIndex>=1&&r.vocIndex<=500,r.noxIndex>=1&&r.noxIndex<=500};
    for(unsigned j=0;j<6;++j) {
      if((r.flags&mask(j))&&sane[j]){sum[j]+=values[j];++count[j];}
      else invalidMask|=mask(j);
    }
    const bool expected=r.version>=2 && r.uptimeSec && r.uptimeSec%1800==0;
    lightExpected|=expected;
    if(expected && (r.flags&FLAG_LIGHT) && r.illuminanceDeciLux<=1200000) {
      lightSumDeci+=r.illuminanceDeciLux;++count[6];lightEpoch=r.epoch;
    } else if(expected) lightGap=true;
  }
  bool valid(unsigned i) const {
    return i<7 && count[i] && (i==6 || !(invalidMask&mask(i)));
  }
  double mean(unsigned i) const {
    if(!valid(i))return NAN;
    if(i==6)return double(lightSumDeci)/count[i]/10.0;
    const double scale=(i==1||i==2||i==3)?100.0:1.0;
    return double(sum[i])/count[i]/scale;
  }
  uint8_t validFlags() const {
    uint8_t result=flags&FLAG_TIME;
    for(unsigned i=0;i<7;++i)if(valid(i))result|=mask(i);
    return result;
  }
};
static_assert(sizeof(HistoryBucket)<=80,"Bounded history query memory");
} // namespace monitor
