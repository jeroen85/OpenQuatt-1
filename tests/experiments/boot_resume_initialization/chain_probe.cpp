#include "policy.h"
#include "normal_power_house_fixture.inc"

#include <cstdio>

namespace {
using namespace oq_resume_probe;

#define id(value) value
#define OQ_ACTUATOR_SECONDARY_ID(suffix) id(hp2_##suffix)
#include "seed_existing_cycle.inc"
#undef OQ_ACTUATOR_SECONDARY_ID
#undef id

// Real dispatcher, extracted request/actuator/incident methods and command
// guard; the fixture supplies ODU registers, sensor inputs, CM and timing.
struct Trial {
  PowerHouseDuo control;
  std::array<Episode, 2> episodes{Episode(test_now_ms, true, false), Episode(test_now_ms, true, false)};
  std::array<Facts, 2> facts{};
  unsigned running_mask;

  explicit Trial(unsigned mask) : running_mask(mask) {
    oq_control_mode_code = 0;
    for (unsigned slot = 0; slot < 2; ++slot) {
      const bool first = slot == 0;
      const bool running = (mask & (1U << slot)) != 0;
      auto& f = facts[slot];
      auto& boot = oq_incident_manager.boot[slot];
      assert(!boot.pending(test_now_ms));
      assert(!boot.protection_hold(test_now_ms));
      oq_incident_manager.inhibited[slot] = !running;
      if (!running) {
        oq_incident_manager.outputs[slot].available_for_start = false;
        f.cycle = Cycle::IDLE;
        assert(episodes[slot].step(test_now_ms, f).action == Action::NORMAL);
        continue;
      }
      control.bus.pumps[slot] = {2, kHouseLevel};
      auto& mode = first ? hp1_set_working_mode : hp2_set_working_mode;
      auto& level = first ? hp1_compressor_level : hp2_compressor_level;
      mode.option = "Heating";
      mode.selected = 2;
      level.option = std::to_string(kHouseLevel);
      level.selected = kHouseLevel;
      control.bus.report(first);
      auto& raw = first ? oq_sources::hp1 : oq_sources::hp2;
      raw.water_out.observe(35, test_now_ms, true);
      raw.defrost.observe(0, test_now_ms, true);
      raw.status_2119.observe(0, test_now_ms, true);
      // Feed the old receipt storage only, to exercise dev's real capture.
      // The old acquisition policy remains DISABLED throughout the trial.
      boot.observe(3999, control.bus.pumps[slot].mode, test_now_ms);
      boot.observe(1999, control.bus.pumps[slot].level, test_now_ms);
      boot.observe(2099, raw.working_mode.value, test_now_ms);
      boot.observe(2103, raw.compressor_frequency.value, test_now_ms);
      const auto safety = oq_boot_resume_runtime::capture(first);
      assert(safety.ready && !safety.abort);
      f = {Cycle::HEATING, Safety::READY, Demand::UNKNOWN, true, kHouseLevel, {}, {}};
      const auto decision = episodes[slot].step(test_now_ms, f);
      assert(decision.action == Action::INITIALIZE && decision.level == kHouseLevel);
      seed_existing_cycle(first, decision.level, test_now_ms);
    }
    assert(control.bus.pending.empty());
    assert((oq_incident_manager.starts == std::array<unsigned, 2>{0, 0}));
    // Deliberate fixture assumption: the actual supervisor still needs proof.
    oq_control_mode_code = 2;
  }

  void request(float watts, uint32_t generation) {
    const auto dispatch = control.dispatch_tick(watts);
    assert(dispatch.output_valid);
    oq_heat_last_loop_ms = 0;
    control.request.tick({test_now_ms, 5000, 15000, PowerHouseDuo::kRequestCadenceMs, 240, 0, 20});
    assert(oq_request_strategy_code == oq_request::STRATEGY_POWER_HOUSE);
    for (unsigned slot = 0; slot < 2; ++slot) {
      if (!(running_mask & (1U << slot))) continue;
      facts[slot].demand = Demand::HEAT;  // Positive permission; final F0 may still be a regular decision.
      facts[slot].request = {true, generation, slot == 0 ? oq_actuator_hp1_req : oq_actuator_hp2_req};
    }
  }

  void apply(unsigned slot, const Decision& decision) {
    assert(decision.action == Action::APPLY || decision.action == Action::STOP);
    const bool first = slot == 0;
    const int mode = oq_request_mode_code;
    TestActuator::Cycle cycle{{test_now_ms}, oq_frequency_runtime::capture(), mode, mode != 0,
                              oq_request::request_mode_option(mode)};
    const int requested = decision.action == Action::STOP ? 0 : decision.level;
    const int applied = control.actuator.apply_level_(first, requested, false, cycle);
    control.actuator.record_transition(first, applied, test_now_ms, 0);
    assert(applied == requested);
  }

  Decision step(unsigned slot) { return episodes[slot].step(test_now_ms, facts[slot]); }

  void confirm(unsigned slot, uint32_t target) {
    // A read after the target, on the fixture's simulated physical bus. This
    // models the receipt contract, not ESPHome transaction provenance.
    const auto& pump = control.bus.pumps[slot];
    facts[slot].receipt = {target, pump.mode, pump.level};
  }
};

void ordinary_positive_request() {
  for (unsigned mask : {1U, 2U, 3U}) {
    reset();
    Trial t(mask);
    ++test_now_ms;
    t.request(mask == 3 ? kDuoHeatW : kSingleHeatW, 1);
    for (unsigned slot = 0; slot < 2; ++slot) {
      if (!(mask & (1U << slot))) {
        assert((slot == 0 ? oq_actuator_hp1_req : oq_actuator_hp2_req) == 0);
        continue;
      }
      auto d = t.step(slot);
      assert(d.action == Action::APPLY && d.level == kHouseLevel);
      t.apply(slot, d);
    }
    t.control.bus.deliver();
    assert(t.control.bus.rejected.empty());
    // Existing identical output does not require a new compressor start.
    assert((oq_incident_manager.starts == std::array<unsigned, 2>{0, 0}));
    assert(t.control.bus.sent.empty());
    for (unsigned slot = 0; slot < 2; ++slot) {
      if (!(mask & (1U << slot))) continue;
      ++test_now_ms;
      assert(t.step(slot).action == Action::APPLY);  // No readback yet.
      t.confirm(slot, 1);
      assert(t.step(slot).action == Action::NORMAL);
      if (mask == 3 && slot == 0) assert(t.step(1).action == Action::APPLY);
    }
  }
}

void ordinary_zero_request() {
  for (unsigned mask : {1U, 2U}) {
    reset();
    Trial t(mask);
    ++test_now_ms;
    t.request(0.0f, 1);
    const unsigned slot = mask == 1 ? 0 : 1;
    assert(t.facts[slot].request.level == 0);
    auto d = t.step(slot);
    assert(d.action == Action::STOP);
    t.apply(slot, d);
    t.control.bus.deliver();
    const bool first = slot == 0;
    const std::vector<ModbusFrame> expected{{first, 3999, 0}, {first, 1999, 0}};
    assert(t.control.bus.sent == expected);
    assert(t.control.bus.pumps[slot].mode == 0 && t.control.bus.pumps[slot].level == 0);
    assert(t.step(slot).action == Action::STOP);
  }
}

void ordinary_modulation_and_readback() {
  for (unsigned mask : {1U, 2U}) {
    reset();
    Trial t(mask);
    ++test_now_ms;
    t.request(3000.0f, 1);
    const unsigned slot = mask == 1 ? 0 : 1;
    auto d = t.step(slot);
    assert(d.action == Action::APPLY && d.level == 8);
    t.apply(slot, d);
    assert(t.control.bus.pumps[slot].level == kHouseLevel);
    t.confirm(slot, d.target);  // Simulated read before dispatch still sees F17.
    assert(t.step(slot).action == Action::APPLY);
    t.control.bus.deliver();
    const std::vector<ModbusFrame> expected{{slot == 0, 1999, 8}};
    assert(t.control.bus.sent == expected);
    assert(t.control.bus.pumps[slot].level == 8);
    assert(t.step(slot).action == Action::APPLY);  // Write is not confirmation.
    t.confirm(slot, d.target);
    assert(t.step(slot).action == Action::NORMAL);
    assert((oq_incident_manager.starts == std::array<unsigned, 2>{0, 0}));
  }
}

void ordinary_minimum_runtime() {
  for (unsigned mask : {1U, 2U}) {
    reset();
    Trial t(mask);
    oq_min_runtime_min.state = 300.0f;
    ++test_now_ms;
    t.request(0.0f, 1);
    const unsigned slot = mask == 1 ? 0 : 1;
    auto d = t.step(slot);
    assert(d.action == Action::APPLY && d.level == 1);  // Ordinary min-run, not a boot hold.
    t.apply(slot, d);
    t.control.bus.deliver();
    const std::vector<ModbusFrame> expected{{slot == 0, 1999, 1}};
    assert(t.control.bus.sent == expected);
    t.confirm(slot, d.target);
    assert(t.step(slot).action == Action::NORMAL);
  }
}

void stop_overrides_queued_positive() {
  reset();
  Trial t(1);
  ++test_now_ms;
  t.request(kSingleHeatW, 1);
  auto d = t.step(0);
  assert(d.action == Action::APPLY);
  // Queue a normal command for the same running level; the live guard must
  // veto it if a hard trip occurs before dispatch. No takeover-specific bus.
  hp1_compressor_command_revalidation_required = true;
  t.apply(0, d);
  assert(!t.control.bus.pending.empty());
  oq_lowflow_fault_active = true;
  t.facts[0].safety = Safety::UNSAFE;
  d = t.step(0);
  assert(d.action == Action::STOP);
  t.apply(0, d);
  t.control.bus.deliver();
  assert(!t.control.bus.rejected.empty());
  assert(t.control.bus.pumps[0].mode == 0 && t.control.bus.pumps[0].level == 0);
  assert(t.step(0).action == Action::STOP);
}
}  // namespace

int main() {
  ordinary_positive_request();
  ordinary_zero_request();
  ordinary_modulation_and_readback();
  ordinary_minimum_runtime();
  stop_overrides_queued_positive();
  std::puts("PASS: initialization -> ordinary Power House request -> actuator -> simulated Modbus");
}
