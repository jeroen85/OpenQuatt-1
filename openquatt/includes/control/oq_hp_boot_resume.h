#pragma once

#include <cmath>
#include <cstdint>

namespace oq_boot_resume {
// Absolute boot deadlines, separate from the ODU communication watchdog.
constexpr uint32_t SAFETY_ACQUISITION_MS = 45000U;
constexpr uint32_t INPUT_ACQUISITION_MS = 120000U;
constexpr uint32_t LIVE_RECOVERY_LIMIT_MS = 300000U;
constexpr uint32_t TELEMETRY_FRESH_MS = 15000U;
constexpr uint32_t COMMAND_FRESH_MS = 45000U;

enum class Phase : uint8_t { DISABLED, OBSERVE, INITIALIZED, RELEASED, STOP_REQUIRED };

struct Sample {
  float value{NAN};
  uint32_t at_ms{0};
  bool seen{false};
  void observe(float next, uint32_t now) {
    value = next;
    at_ms = now;
    seen = true;
  }
  bool fresh(uint32_t now, uint32_t age) const {
    return seen && std::isfinite(value) && static_cast<uint32_t>(now - at_ms) <= age;
  }
};

// One owner per ODU. Seed existing control state once, then allow only a
// regular actuator target. No fixed modulation level or timer after adoption.
class Policy {
 public:
  void begin(bool eligible, uint32_t now, bool live = false) {
    *this = {};
    phase_ = eligible ? Phase::OBSERVE : Phase::DISABLED;
    started_ms_ = now;
    live_ = live;
  }
  void observe(uint16_t address, float value, uint32_t now) {
    Sample* sample = address == 3999   ? &requested_mode_
                     : address == 1999 ? &requested_level_
                     : address == 2099 ? &actual_mode_
                     : address == 2103 ? &frequency_
                                       : nullptr;
    if (sample == nullptr) return;
    sample->observe(value, now);
    if (!active_()) return;
    const bool valid =
        std::isfinite(value) && (address == 3999 ? value == 2.0f
                                 : address == 1999 ? value >= 1.0f && value <= 20.0f && std::floor(value) == value
                                 : address == 2099 ? value == 2.0f || value == 4.0f
                                                   : value >= 0.0f);
    // Standby command, zero request or invalid feedback is irrevocable.
    // Defrost mode and a temporarily paused compressor can be ODU-owned:
    // revoke regular output immediately; only fresh cycle proof may retain it.
    if (!valid) {
      cancel();
      return;
    }
    if ((address == 2099 && value != 2.0f) || (address == 2103 && value <= 0.5f))
      target_ = reading_ = confirmed_ = 0;
    const uint8_t bit = address == 3999 ? 1U : address == 1999 ? 2U : 0U;
    if (bit && (reading_ & bit)) {
      reading_ &= ~bit;
      const bool matches = address == 3999 ? value == 2.0f : value == target_;
      if (matches)
        confirmed_ |= bit;
      else
        confirmed_ &= ~bit;
    }
  }
  void cancel() {
    if (!active_()) return;
    phase_ = Phase::STOP_REQUIRED;
    target_ = reading_ = confirmed_ = 0;
  }
  bool pending(uint32_t now) const {
    return active_() && static_cast<uint32_t>(now - started_ms_) < (waited_for_ot_ ? LIVE_RECOVERY_LIMIT_MS : INPUT_ACQUISITION_MS);
  }
  bool live() const { return live_; }
  bool handoff_complete() const { return phase_ == Phase::RELEASED; }
  bool observed_standby(uint32_t now) const {
    return actual_mode_.fresh(now, TELEMETRY_FRESH_MS) && actual_mode_.value == 0.0f &&
           frequency_.fresh(now, TELEMETRY_FRESH_MS) && frequency_.value >= 0.0f && frequency_.value <= 0.5f;
  }
  bool initialized(uint32_t now) const { return pending(now) && phase_ == Phase::INITIALIZED; }
  void stop_settled() {
    if (phase_ == Phase::STOP_REQUIRED) phase_ = Phase::DISABLED;
  }
  bool stop_required(uint32_t now) const {
    return phase_ == Phase::STOP_REQUIRED || (active_() && !pending(now));
  }
  bool protected_readback_ready(uint32_t now) const {
    return requested_mode_.fresh(now, TELEMETRY_FRESH_MS) && requested_mode_.value == 2.0f &&
           requested_level_.fresh(now, COMMAND_FRESH_MS) && requested_level_.value >= 1.0f &&
           requested_level_.value <= 20.0f && std::floor(requested_level_.value) == requested_level_.value &&
           actual_mode_.fresh(now, TELEMETRY_FRESH_MS) &&
           (actual_mode_.value == 2.0f || actual_mode_.value == 4.0f) &&
           frequency_.fresh(now, TELEMETRY_FRESH_MS) && frequency_.value >= 0.0f;
  }
  bool readback_ready(uint32_t now) const {
    return protected_readback_ready(now) && actual_mode_.value == 2.0f && frequency_.value > 0.5f;
  }
  int level() const {
    return requested_level_.seen && std::isfinite(requested_level_.value) && requested_level_.value >= 1.0f &&
                   requested_level_.value <= 20.0f
               ? static_cast<int>(requested_level_.value)
               : 0;
  }
  // inputs_ready refers to a current completed regular decision, not a
  // prerequisite for initialising the real physical state.
  int update(uint32_t now, bool abort, bool safety_ready, bool inputs_ready, bool allow_resume, bool waiting_ot = false,
             bool protected_cycle = false) {
    if (!pending(now)) {
      cancel();
      return 0;
    }
    safety_ready = safety_ready && (protected_cycle ? protected_readback_ready(now) : readback_ready(now));
    if (abort || (safety_seen_ && !safety_ready) ||
        (!safety_seen_ && static_cast<uint32_t>(now - started_ms_) >= SAFETY_ACQUISITION_MS)) {
      cancel();
      return 0;
    }
    if (!safety_seen_ && safety_ready && live_ && waiting_ot) waited_for_ot_ = true;
    safety_seen_ = safety_seen_ || safety_ready;
    if (!safety_ready) return 0;
    // The existing ODU owns defrost/oil return. No regular target, new start
    // or extra recovery window. Wait for fresh ordinary heating again.
    if (protected_cycle) {
      target_ = reading_ = confirmed_ = 0;
      return 0;
    }
    if (live_ && waiting_ot) {
      // The old actuator target cannot survive loss of input data.
      target_ = reading_ = confirmed_ = 0;
      inputs_ready = false;
    }
    if (phase_ == Phase::OBSERVE && allow_resume) {
      phase_ = Phase::INITIALIZED;
      return level();
    }
    if (phase_ == Phase::INITIALIZED) {
      if (!allow_resume) {
        cancel();
      } else if (inputs_ready && target_ && confirmed_ == 3U && level() == target_) {
        phase_ = Phase::RELEASED;
      }
    }
    return 0;
  }
  void set_target(uint32_t now, int level) {
    if (level <= 0 || level > 20) {
      cancel();
      return;
    }
    if (!initialized(now)) return;
    if (target_ == level) return;
    target_ = static_cast<uint8_t>(level);
    reading_ = confirmed_ = 0;
  }
  bool allows_target(uint32_t now, uint16_t address, int value) const {
    return initialized(now) && readback_ready(now) && target_ &&
           ((address == 3999 && value == 2) || (address == 1999 && value == target_));
  }
  // Called at the bus dispatch boundary, not on enqueue or an optimistic
  // state publish. A new target or another relevant write revokes old proof.
  void dispatched(uint16_t start, uint16_t count, bool write) {
    reading_ = 0;
    if (!active_() || !target_ || !count) return;
    const uint32_t end = static_cast<uint32_t>(start) + count;
    const uint8_t mask = (start <= 3999U && end > 3999U ? 1U : 0U) |
                         (start <= 1999U && end > 1999U ? 2U : 0U);
    if (write)
      confirmed_ &= ~mask;
    else
      reading_ = mask;
  }

 private:
  bool active_() const { return phase_ == Phase::OBSERVE || phase_ == Phase::INITIALIZED; }
  Phase phase_{Phase::DISABLED};
  bool safety_seen_{false}, live_{false}, waited_for_ot_{false};
  uint8_t target_{0}, reading_{0}, confirmed_{0};
  uint32_t started_ms_{0};
  Sample requested_mode_, requested_level_, actual_mode_, frequency_;
};
}  // namespace oq_boot_resume
