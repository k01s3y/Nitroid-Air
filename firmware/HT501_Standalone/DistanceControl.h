#pragma once
#include <stdint.h>

// Pure hand policy: sensor millimetres, no calibration, bus, GPIO or NVS.
// Explicit web changes bump settingsRevision; gesture actions do not.
// sensorReady must exclude disabled/unhealthy drivers. A fresh invalid range is
// only a bounded absence heuristic, never a measured zero-centimetre distance.
class DistanceControl {
 public:
  enum class Action : uint8_t { None, Brightness, Toggle };
  struct Result { Action action = Action::None; uint8_t brightness = 0; bool armed = false; };
  bool armed() const { return phase_ == Phase::Brightness; }
  bool frozen() const { return armed() && frozen_; }

  Result step(uint32_t sampleCount, uint32_t sampleMs, bool valid,
              uint16_t rawMm, uint32_t now, bool screenOn,
              bool brightnessEnabled, bool toggleEnabled,
              uint8_t effectiveBrightness, uint32_t settingsRevision,
              bool sensorReady = true) {
    Result result;
    const bool newSample = !haveCount_ || sampleCount != seenCount_;
    haveCount_ = true; seenCount_ = sampleCount;
    if (!haveRevision_) { haveRevision_ = true; revision_ = settingsRevision; }
    else if (revision_ != settingsRevision) {
      revision_ = settingsRevision; cancel(); clearKind_ = 0;
      haveSampleTime_ = false; toggleAllowed_ = false; brightnessLock_ = false;
      return result; // Current frame cannot cross a mode/settings boundary.
    }
    if (!sensorReady || (!brightnessEnabled && !toggleEnabled)) {
      cancel(); clearKind_ = 0; haveSampleTime_ = false;
      return result; // A disabled/broken driver cannot prove absence.
    }
    if (armed() && (!screenOn || !brightnessEnabled)) {
      cancel(); clearKind_ = 0; haveSampleTime_ = false;
      return result;
    }
    // Expire BEFORE a late new frame could revive the old lease. No absolute
    // session timeout while genuinely fresh in-band measurements continue.
    if (armed() && uint32_t(now - lastReliableMs_) >= 1200) cancel();
    const bool fresh = uint32_t(now - sampleMs) < 350 &&
        !(newSample && haveSampleTime_ && uint32_t(sampleMs - lastSampleMs_) >= 0x80000000u);
    if (!fresh) {
      if (armed()) freeze(); else cancel();
      clearKind_ = 0;
      result.armed = armed(); return result;
    }
    const bool good = valid && rawMm > 0 && rawMm <= 2000;
    if (!newSample) {
      if (!good) { if (armed()) freeze(); else cancel(); }
      result.armed = armed(); return result;
    }
    if (haveSampleTime_ && uint32_t(sampleMs - lastSampleMs_) > 350) {
      if (armed()) freeze(); else cancel();
      clearKind_ = 0;
    }
    haveSampleTime_ = true; lastSampleMs_ = sampleMs;
    updateRelease(good, rawMm, sampleMs);
    if (!good) {
      if (armed()) freeze(); else cancel();
      result.armed = armed(); return result;
    }
    if (armed()) return updateArmed(rawMm, sampleMs, now, effectiveBrightness);

    // Two actual new near frames, without the five-frame brightness median.
    // A failed/consumed attempt must clear again; it never fires later on a timer.
    if (rawMm <= 150) {
      if (!toggleEnabled || !toggleAllowed_) { cancel(); return result; }
      if (phase_ != Phase::Near) { cancel(); phase_ = Phase::Near; return result; }
      toggleAllowed_ = false; cancel(); clearKind_ = 0;
      if (!haveToggle_ || uint32_t(now - lastToggleMs_) >= 1200) {
        haveToggle_ = true; lastToggleMs_ = now; result.action = Action::Toggle;
      }
      return result;
    }
    if (!screenOn || !brightnessEnabled || rawMm < 200 || rawMm > 400) {
      cancel(); return result;
    }
    if (phase_ == Phase::Near) cancel();
    const uint16_t filtered = push(rawMm);
    if (filterCount_ < 5) return result;
    if (phase_ != Phase::BrightHold) {
      phase_ = Phase::BrightHold; holdMs_ = sampleMs; holdLow_ = holdHigh_ = filtered;
    } else {
      if (filtered < holdLow_) holdLow_ = filtered;
      if (filtered > holdHigh_) holdHigh_ = filtered;
      if (holdHigh_ - holdLow_ > 15) {
        holdMs_ = sampleMs; holdLow_ = holdHigh_ = filtered;
      } else if (uint32_t(sampleMs - holdMs_) >= 700) {
        phase_ = Phase::Brightness; lastReliableMs_ = sampleMs; lastActionMs_ = now;
        setTarget(filtered);
        toggleAllowed_ = false; brightnessLock_ = true; clearKind_ = 0;
      }
    }
    result.armed = armed();
    return result; // Capture has no immediate level jump; following frames slew.
  }

 private:
  enum class Phase : uint8_t { Idle, BrightHold, Brightness, Near };
  Phase phase_ = Phase::Idle;
  uint16_t filter_[5]{};
  uint8_t filterCount_ = 0, filterNext_ = 0;
  uint16_t holdLow_ = 0, holdHigh_ = 0, lastTargetMm_ = 0;
  uint8_t target_ = 1, clearSamples_ = 0, clearKind_ = 0; // 1=far, 2=absence.
  uint32_t seenCount_ = 0, revision_ = 0, lastSampleMs_ = 0;
  uint32_t holdMs_ = 0, lastReliableMs_ = 0, lastActionMs_ = 0, clearMs_ = 0, lastToggleMs_ = 0;
  bool haveCount_ = false, haveRevision_ = false, haveSampleTime_ = false;
  bool toggleAllowed_ = true, brightnessLock_ = false, frozen_ = false, haveToggle_ = false;
  static int magnitude(int n) { return n < 0 ? -n : n; }
  static uint8_t clamp(int n) { return uint8_t(n < 1 ? 1 : (n > 100 ? 100 : n)); }
  void updateRelease(bool good, uint16_t rawMm, uint32_t sampleMs) {
    const uint8_t kind = !good ? 2 :
        ((brightnessLock_ ? rawMm > 450 : rawMm >= 200) ? 1 : 0);
    if (!kind) { clearKind_ = 0; return; }
    if (clearKind_ != kind) {
      clearKind_ = kind; clearMs_ = sampleMs; clearSamples_ = 1;
    } else if (clearSamples_ < 255) ++clearSamples_;
    const bool released = kind == 1 ?
        (clearSamples_ >= 2 && uint32_t(sampleMs - clearMs_) >= 200) :
        (clearSamples_ >= 8 && uint32_t(sampleMs - clearMs_) >= 800);
    if (released) {
      // Positive far/long absence finishes a brightness session before allowing
      // a new, separate near pass. Lowering directly to near cannot release it.
      if (brightnessLock_ && armed()) cancel();
      brightnessLock_ = false; toggleAllowed_ = true;
    }
  }
  void freeze() { frozen_ = true; filterCount_ = filterNext_ = 0; }
  Result updateArmed(uint16_t rawMm, uint32_t sampleMs, uint32_t now, uint8_t effectiveBrightness) {
    Result result; result.armed = true;
    if (rawMm < 180 || rawMm > 430) { freeze(); return result; }
    const uint16_t mm = rawMm < 200 ? 200 : (rawMm > 400 ? 400 : rawMm);
    const uint16_t filtered = push(mm);
    if (frozen_) {
      if (filterCount_ < 3) return result;
      frozen_ = false; setTarget(filtered); // No old pending ramp after dropout.
    }
    lastReliableMs_ = sampleMs;
    // Endpoints bypass deadband, so one capture can always reach both 1 and 100.
    if (filtered == 200 || filtered == 400 || magnitude(int(filtered) - int(lastTargetMm_)) >= 15)
      setTarget(filtered);
    const uint8_t effective = clamp(effectiveBrightness);
    if (uint32_t(now - lastActionMs_) >= 100 && target_ != effective) {
      const int delta = int(target_) - int(effective);
      const int amount = delta > 5 ? 5 : (delta < -5 ? -5 : delta);
      result.action = Action::Brightness; result.brightness = clamp(int(effective) + amount);
      lastActionMs_ = now;
    }
    return result;
  }
  void cancel() {
    phase_ = Phase::Idle; filterCount_ = filterNext_ = 0; frozen_ = false;
    // Release and cooldown locks intentionally survive ordinary cancellation.
  }
  uint16_t push(uint16_t value) {
    filter_[filterNext_] = value; filterNext_ = uint8_t((filterNext_ + 1) % 5);
    if (filterCount_ < 5) ++filterCount_;
    uint16_t sorted[5];
    for (uint8_t i = 0; i < filterCount_; ++i) {
      uint8_t j = i;
      while (j && sorted[j - 1] > filter_[i]) { sorted[j] = sorted[j - 1]; --j; }
      sorted[j] = filter_[i];
    }
    return sorted[filterCount_ / 2];
  }
  void setTarget(uint16_t mm) {
    const uint16_t bounded = mm < 200 ? 200 : (mm > 400 ? 400 : mm);
    target_ = uint8_t(1 + ((uint32_t(bounded - 200) * 99 + 100) / 200));
    lastTargetMm_ = bounded;
  }
};
