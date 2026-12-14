#pragma once

#include <cstdint>

// Host-only replacement experiment. No ESPHome, writes, NVS or new CM.
namespace oq_resume_probe {

enum class Cycle : uint8_t { UNKNOWN, IDLE, STOPPING, HEATING, PROTECTION };
enum class Safety : uint8_t { UNKNOWN, READY, UNSAFE };
enum class Demand : uint8_t { UNKNOWN, WAIT_OT, HEAT, OFF };
enum class Action : uint8_t { HOLD, INITIALIZE, PROTECT, APPLY, NORMAL, STOP };

struct Request {
  // Completed ordinary request, not the timestamp at dispatcher entry.
  // Valid only for the current completed dispatch and source selection.
  bool valid{false};
  uint32_t generation{0};
  int level{0};
};
struct Receipt {
  // The adapter must associate a physical read with this unit and target.
  // Optimistic publish, write echo or a pre-target read is not a receipt.
  uint32_t target{0};
  int mode{0}, level{0};
};
struct Facts {
  Cycle cycle{Cycle::UNKNOWN};
  Safety safety{Safety::UNKNOWN};
  Demand demand{Demand::UNKNOWN};
  bool technical_release{false};
  int observed_level{0};
  Request request{};
  Receipt receipt{};
};
struct Decision {
  Action action;
  int level{0};
  uint32_t target{0};
};

// Only the boot owner calls step(). NORMAL and STOP delegate to the existing
// lifecycle; neither is an authorization to start. An independent safety stop
// is never gated by this object. Eligibility includes durable reset admission.
class Episode {
 public:
  Episode(uint32_t boot_ms, bool eligible, bool controller_dip)
      : boot_ms_(boot_ms), dip_(controller_dip), phase_(eligible ? Phase::OBSERVE : Phase::DONE) {}

  Decision step(uint32_t now, const Facts& f) {
    if (phase_ == Phase::DONE) return {Action::NORMAL};
    if (phase_ == Phase::STOP) return {Action::STOP};
    const uint32_t elapsed = now - boot_ms_;
    if (f.safety == Safety::UNSAFE || f.demand == Demand::OFF || f.cycle == Cycle::STOPPING)
      return reject_();
    if (f.cycle == Cycle::IDLE) {
      if (safety_seen_ || phase_ != Phase::OBSERVE) return reject_();
      phase_ = Phase::DONE;
      return {Action::NORMAL};
    }
    if (f.safety != Safety::READY || f.cycle == Cycle::UNKNOWN) {
      if (safety_seen_ || elapsed >= 45000U) return reject_();
      return {Action::HOLD};
    }
    if (!safety_seen_) {
      if (elapsed >= 45000U) return reject_();
      // A late disappearance of OT after first safety proof cannot grant a
      // fresh extension. Unknown non-OT data never get the extended wait.
      ot_wait_seen_ = dip_ && f.demand == Demand::WAIT_OT;
      safety_seen_ = true;
    }
    const uint32_t limit = ot_wait_seen_ && f.demand != Demand::UNKNOWN ? 300000U : 120000U;
    if (elapsed >= limit) return reject_();
    if (phase_ != Phase::OBSERVE && !f.technical_release) return reject_();
    if (phase_ == Phase::HANDOFF && f.demand != Demand::HEAT) return reject_();
    if (f.cycle == Cycle::PROTECTION) {
      // Do not write compressor mode or level during an ODU-owned cycle.
      // Invalidate any previous target. The regular protection remains owner.
      forget_target_(f.request.generation);
      return {Action::PROTECT};
    }
    if (f.cycle != Cycle::HEATING || f.observed_level < 1 || f.observed_level > 20) return reject_();
    if (phase_ == Phase::OBSERVE) {
      if (!f.technical_release) return {Action::HOLD};
      // Seed the actual ordinary state BEFORE asking the strategy to produce
      // a valid demand. Requiring its output here recreates the old circular
      // candidate prediction. INITIALIZE is never a write authorization.
      phase_ = f.demand == Demand::HEAT ? Phase::HANDOFF : Phase::WAIT_DEMAND;
      forget_target_(f.request.generation);
      return {Action::INITIALIZE, f.observed_level};
    }
    if (phase_ == Phase::WAIT_DEMAND) {
      if (f.demand != Demand::HEAT) {
        forget_target_(f.request.generation);
        return {Action::HOLD};
      }
      phase_ = Phase::HANDOFF;
    }
    if (!f.request.valid || f.request.generation == 0) {
      forget_target_(f.request.generation);
      return {Action::HOLD};
    }
    if (last_request_ != 0 && !newer_(f.request.generation, last_request_)) {
      if (f.request.generation != last_request_ || target_ == 0) {
        forget_target_(f.request.generation);
        return {Action::HOLD};
      }
      // A generation names an immutable completed regular decision.
      if (f.request.level != target_level_) return reject_();
    }
    last_request_ = f.request.generation;
    if (f.request.level <= 0 || f.request.level > 20) return reject_();
    if (target_ == 0 || target_level_ != f.request.level) {
      target_ = last_request_;
      target_level_ = f.request.level;
      // A receipt on the first observation of a new target cannot release it.
      return {Action::APPLY, target_level_, target_};
    }
    if (f.receipt.target == target_ && f.receipt.mode == 2 && f.receipt.level == target_level_) {
      phase_ = Phase::DONE;
      return {Action::NORMAL};
    }
    return {Action::APPLY, target_level_, target_};
  }

 private:
  enum class Phase : uint8_t { OBSERVE, WAIT_DEMAND, HANDOFF, DONE, STOP };
  static bool newer_(uint32_t a, uint32_t b) {
    const uint32_t delta = a - b;
    return delta != 0 && delta < 0x80000000U;
  }
  void forget_target_(uint32_t generation) {
    if (generation != 0 && (last_request_ == 0 || newer_(generation, last_request_))) last_request_ = generation;
    target_ = 0;
    target_level_ = 0;
  }
  Decision reject_() {
    phase_ = Phase::STOP;
    return {Action::STOP};
  }
  const uint32_t boot_ms_;
  const bool dip_;
  Phase phase_;
  bool safety_seen_{false}, ot_wait_seen_{false};
  uint32_t last_request_{0}, target_{0};
  int target_level_{0};
};
}  // namespace oq_resume_probe
