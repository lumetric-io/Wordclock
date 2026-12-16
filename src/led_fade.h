#pragma once

#include <stddef.h>
#include <stdint.h>

#include <vector>

// Moves a set of LED channel values to a new target gradually.
//
// Changing colour used to hit every lit LED in one show(): on a 50x50 that is
// a step of about 1 A on the 5 V rail. The first picture after boot and
// switching the clock back on are the same kind of step, from black.
//
// Progress is counted in capped increments, not derived from the wall clock. A
// loop that stalls halfway (MQTT reconnect, update check) therefore resumes the
// fade where it was instead of jumping to the end, which would be the very step
// this class exists to prevent.
class LedFade {
public:
  static constexpr unsigned long DURATION_MS = 400;
  static constexpr unsigned long STEP_MS = 20;       // refresh interval while fading
  static constexpr unsigned long MAX_ADVANCE_MS = 50;  // most progress one refresh may make

  // Drop to black at once; the next target fades in from there.
  void toBlack() {
    from_.clear();
    target_.clear();
    progressMs_ = DURATION_MS;
  }

  // Aim for `target`. An unchanged target only advances the running fade, so
  // this can be called on every frame. A new one starts from whatever is on
  // display now, which keeps dragging through a colour picker smooth.
  void setTarget(const std::vector<uint8_t>& target, unsigned long nowMs) {
    advance(nowMs);
    if (target == target_) return;
    std::vector<uint8_t> from(target.size(), 0);
    if (target.size() == target_.size()) {
      for (size_t i = 0; i < from.size(); ++i) from[i] = at(i);
    }
    from_ = from;
    target_ = target;
    progressMs_ = 0;
  }

  void advance(unsigned long nowMs) {
    unsigned long elapsed = nowMs - lastMs_;
    lastMs_ = nowMs;
    if (!active()) return;
    if (elapsed > MAX_ADVANCE_MS) elapsed = MAX_ADVANCE_MS;
    progressMs_ += elapsed;
    if (progressMs_ > DURATION_MS) progressMs_ = DURATION_MS;
  }

  // Value to put on the LED now.
  uint8_t at(size_t i) const {
    if (i >= target_.size()) return 0;
    if (!active()) return target_[i];
    const long from = from_[i];
    const long delta = static_cast<long>(target_[i]) - from;
    return static_cast<uint8_t>(
        from + delta * static_cast<long>(progressMs_) / static_cast<long>(DURATION_MS));
  }

  bool active() const { return progressMs_ < DURATION_MS; }

private:
  std::vector<uint8_t> from_;
  std::vector<uint8_t> target_;
  unsigned long progressMs_ = DURATION_MS;
  unsigned long lastMs_ = 0;
};
