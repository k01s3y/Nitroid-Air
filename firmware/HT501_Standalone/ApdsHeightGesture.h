#pragma once

#include <stdint.h>

// Relative reflected-IR changes from the existing U/D/L/R FIFO samples.
// This is not a distance measurement or SparkFun's NEAR/FAR implementation.
// No I2C, GPIO, clock, display, allocation or persistent-storage operations.
class ApdsHeightGesture {
 public:
  enum class Event : uint8_t { None, Near, Far };

  void setEnabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    cancelTracking();
  }
  bool enabled() const { return enabled_; }
  bool armed() const { return armed_; }
  bool claimed() const { return claimed_; }

  void resetSession() {
    cancelTracking();
    claimed_ = false;
  }
  void tick(uint32_t now) {
    if (haveSample_ && uint32_t(now-lastSampleMs_) > 350) cancelTracking();
  }

  Event sample(uint32_t now, const uint8_t values[4]) {
    tick(now);
    if (!enabled_) return Event::None;
    haveSample_ = true;
    lastSampleMs_ = now;
    unsigned clipped = 0;
    for (unsigned i=0; i<4; ++i) {
      if (values[i] < 20) { cancelTracking(); return Event::None; }
      clipped += values[i] >= 250;
    }
    if (clipped && clipped != 4) {
      resetCandidate();
      // During departure from a fully clipped baseline, unequal channels may
      // leave clipping at different times. Wait until all four are usable.
      if (!(armed_ && saturatedAnchor_)) cancelTracking();
      return Event::None;
    }
    if (!centered(values)) { cancelTracking(); return Event::None; }

    if (!armed_) {
      if (!holding_ || !stable(values)) {
        setAnchor(values, clipped == 4);
        holding_ = true;
        holdStartMs_ = now;
        holdSamples_ = 1;
        return Event::None;
      }
      if (holdSamples_ < 255) ++holdSamples_;
      if (uint32_t(now-holdStartMs_) >= 700 && holdSamples_ >= 16) {
        armed_ = claimed_ = true;
        setAnchor(values, clipped == 4);
        resetCandidate();
      }
      return Event::None;
    }

    if (clipped == 4) {
      // Clipping cannot prove further approach. A sustained four-channel
      // plateau can, however, become a conservative lower-bound FAR baseline.
      if (!saturatedAnchor_) {
        if (candidate_ != Saturated) startCandidate(Saturated, now);
        else if (candidateSamples_ < 255) ++candidateSamples_;
        if (candidateSamples_ >= 3 && uint32_t(now-candidateMs_) >= 80) {
          setAnchor(values, true);
          resetCandidate();
        }
      } else resetCandidate();
      return Event::None;
    }
    if (difference(ratio(values,0,1), ratio(anchor_,0,1)) > 12 ||
        difference(ratio(values,2,3), ratio(anchor_,2,3)) > 12) {
      // A sideways swipe changes channel balance, unlike a centered Z move.
      cancelTracking();
      return Event::None;
    }

    bool near = !saturatedAnchor_, far = true;
    int lowFraction = 1000, highFraction = -1000;
    for (unsigned i=0; i<4; ++i) {
      const int delta = int(values[i])-int(anchor_[i]);
      const int threshold = maximum(8, (int(anchor_[i])+4)/5);
      near = near && delta >= threshold;
      far = far && -delta >= threshold;
      const int fraction = delta*100/int(anchor_[i]);
      if (fraction < lowFraction) lowFraction = fraction;
      if (fraction > highFraction) highFraction = fraction;
    }
    const uint8_t motion = highFraction-lowFraction <= 20 ?
                            (near ? Near : far ? Far : None) : None;
    if (!motion) { resetCandidate(); return Event::None; }
    if (candidate_ != motion) startCandidate(motion, now);
    else if (candidateSamples_ < 255) ++candidateSamples_;
    if (candidateSamples_ < 3 || uint32_t(now-candidateMs_) < 80 ||
        (haveEvent_ && uint32_t(now-lastEventMs_) < 700)) return Event::None;

    const Event event = motion == Near ? Event::Near : Event::Far;
    setAnchor(values, false);
    resetCandidate();
    haveEvent_ = true;
    lastEventMs_ = now;
    return event;
  }

 private:
  enum : uint8_t { None=0, Near=1, Far=2, Saturated=3 };
  bool enabled_=false, armed_=false, claimed_=false, holding_=false;
  bool haveSample_=false, haveEvent_=false, saturatedAnchor_=false;
  uint8_t anchor_[4]{}, holdSamples_=0, candidate_=None, candidateSamples_=0;
  uint32_t holdStartMs_=0, lastSampleMs_=0, candidateMs_=0, lastEventMs_=0;

  static int maximum(int a,int b) { return a>b?a:b; }
  static int difference(int a,int b) { return a>b?a-b:b-a; }
  static int ratio(const uint8_t v[4],unsigned a,unsigned b) {
    return (int(v[a])-int(v[b]))*100/(int(v[a])+int(v[b]));
  }
  static bool centered(const uint8_t v[4]) {
    return difference(ratio(v,0,1),0)<=35 && difference(ratio(v,2,3),0)<=35;
  }
  bool stable(const uint8_t values[4]) const {
    for(unsigned i=0; i<4; ++i)
      if(difference(values[i],anchor_[i]) > maximum(6,(int(anchor_[i])*8+99)/100)) return false;
    return true;
  }
  void setAnchor(const uint8_t values[4],bool saturated) {
    for(unsigned i=0; i<4; ++i) anchor_[i] = saturated ? 255 : values[i];
    saturatedAnchor_ = saturated;
  }
  void startCandidate(uint8_t motion,uint32_t now) {
    candidate_ = motion;
    candidateMs_ = now;
    candidateSamples_ = 1;
  }
  void resetCandidate() { candidate_ = None; candidateSamples_ = 0; }
  void cancelTracking() {
    armed_ = holding_ = haveSample_ = saturatedAnchor_ = false;
    holdSamples_ = 0;
    resetCandidate();
    // claimed_ survives cancellation/disable so this session cannot end with
    // an accidental directional screen toggle. resetSession() releases it.
  }
};
