#include <cassert>
#include <cstdio>
#include <cstdint>

#include "policy.h"

using namespace oq_resume_probe;

static Facts heating(Demand demand = Demand::HEAT) {
  return {Cycle::HEATING, Safety::READY, demand, true, 8, {}, {}};
}
static void expect(Episode& episode, uint32_t now, const Facts& facts, Action action, int level = 0,
                   uint32_t target = 0) {
  const auto out = episode.step(now, facts);
  assert(out.action == action && out.level == level && out.target == target);
}
static void normal_handoff() {
  Episode ep(0, true, false);
  expect(ep, 0, {}, Action::HOLD);
  auto f = heating();
  f.technical_release = false;
  expect(ep, 30000, f, Action::HOLD);
  f.technical_release = true;
  f.request = {true, 10, 4};  // Old strategy request, from before initialization.
  expect(ep, 60000, f, Action::INITIALIZE, 8);
  expect(ep, 60001, f, Action::HOLD);
  f.request = {true, 11, 6};
  f.receipt = {11, 2, 6};  // Even a matching preexisting receipt cannot release a new target.
  expect(ep, 61000, f, Action::APPLY, 6, 11);
  f.receipt = {};
  f.request = {true, 12, 6};  // Identical ordinary decisions do not create new targets.
  expect(ep, 62000, f, Action::APPLY, 6, 11);
  f.receipt = {11, 2, 6};
  expect(ep, 63000, f, Action::NORMAL);
  expect(ep, 301000, {}, Action::NORMAL);
}
static void zero_and_stop() {
  for (int kind = 0; kind < 4; ++kind) {
    Episode ep(0, true, false);
    auto f = heating();
    expect(ep, 1000, f, Action::INITIALIZE, 8);
    f.request = {false, 1, 0};  // Empty/masked is not a decision.
    expect(ep, 1001, f, Action::HOLD);
    f.request = {true, 2, 7};
    expect(ep, 1002, f, Action::APPLY, 7, 2);
    f.receipt = {2, 2, 7};
    if (kind == 0) f.request = {true, 3, 0};  // Valid regular F0.
    if (kind == 1) f.safety = Safety::UNSAFE;
    if (kind == 2) f.demand = Demand::OFF;
    if (kind == 3) f.cycle = Cycle::STOPPING;
    expect(ep, 1003, f, Action::STOP);
    expect(ep, 1004, heating(), Action::STOP);  // Cannot re-open after a veto.
  }
}
static void deadlines() {
  Episode missing(0, true, false);
  expect(missing, 44999, {}, Action::HOLD);
  expect(missing, 45000, heating(), Action::STOP);  // Late first proof.
  Episode planned(0, true, false);
  auto f = heating(Demand::WAIT_OT);
  f.technical_release = false;
  expect(planned, 40000, f, Action::HOLD);
  expect(planned, 120000, f, Action::STOP);
  Episode dip(0, true, true);
  expect(dip, 40000, f, Action::HOLD);
  expect(dip, 150000, f, Action::HOLD);
  f.demand = Demand::HEAT;
  f.technical_release = true;
  expect(dip, 290000, f, Action::INITIALIZE, 8);
  f.request = {true, 1, 8};
  expect(dip, 299999, f, Action::APPLY, 8, 1);
  f.receipt = {1, 2, 8};
  expect(dip, 300000, f, Action::STOP);
  Episode no_ot(0, true, true);
  expect(no_ot, 40000, heating(Demand::UNKNOWN), Action::INITIALIZE, 8);
  expect(no_ot, 120000, heating(Demand::WAIT_OT), Action::STOP);
  Episode lost(0, true, true);
  expect(lost, 40000, heating(Demand::WAIT_OT), Action::INITIALIZE, 8);
  auto stale = heating(Demand::WAIT_OT);
  stale.safety = Safety::UNKNOWN;
  expect(lost, 40001, stale, Action::STOP);
  Episode other_source(0, true, true);
  expect(other_source, 40000, heating(Demand::WAIT_OT), Action::INITIALIZE, 8);
  expect(other_source, 120000, heating(Demand::UNKNOWN), Action::STOP);
  Episode wrap(UINT32_MAX - 1000U, true, false);
  expect(wrap, 3000, heating(), Action::INITIALIZE, 8);
}
static void readback_and_protection() {
  Episode ep(0, true, false);
  auto f = heating();
  expect(ep, 1000, f, Action::INITIALIZE, 8);
  f.request = {true, 1, 7};
  expect(ep, 1001, f, Action::APPLY, 7, 1);
  f.request = {true, 2, 6};
  f.receipt = {1, 2, 7};
  expect(ep, 1002, f, Action::APPLY, 6, 2);
  f.receipt = {2, 0, 6};
  expect(ep, 1003, f, Action::APPLY, 6, 2);
  f.request = {true, 1, 7};  // Stale decision.
  expect(ep, 1004, f, Action::HOLD);
  f.request = {true, 2, 6};
  f.receipt = {2, 2, 6};
  f.cycle = Cycle::PROTECTION;
  expect(ep, 1005, f, Action::PROTECT);
  f.cycle = Cycle::HEATING;
  expect(ep, 1006, f, Action::HOLD);  // The pre-protection decision is no longer sufficient.
  f.request = {true, 3, 6};
  expect(ep, 1007, f, Action::APPLY, 6, 3);
  f.receipt = {3, 2, 6};
  expect(ep, 1008, f, Action::NORMAL);
  Episode protected_stop(0, true, false);
  f = heating();
  f.cycle = Cycle::PROTECTION;
  expect(protected_stop, 40000, f, Action::PROTECT);
  expect(protected_stop, 120000, f, Action::STOP);  // Ordinary stop; ODU protection remains authoritative.
  Episode hard_stop(0, true, false);
  expect(hard_stop, 40000, f, Action::PROTECT);
  f.safety = Safety::UNSAFE;
  expect(hard_stop, 40001, f, Action::STOP);
}
static void single_and_duo() {
  for (unsigned active = 1; active <= 2; ++active) {
    Episode hp1(0, true, false), hp2(0, true, false);
    auto idle = heating();
    idle.cycle = Cycle::IDLE;
    idle.observed_level = 0;
    auto& running = active == 1 ? hp1 : hp2;
    auto& stopped = active == 1 ? hp2 : hp1;
    expect(stopped, 1000, idle, Action::NORMAL);
    expect(running, 1000, heating(), Action::INITIALIZE, 8);
    expect(stopped, 2000, heating(), Action::NORMAL);  // Not initialized by another unit's evidence.
  }
  Episode hp1(0, true, false), hp2(0, true, false);
  auto a = heating(), b = heating();
  b.observed_level = 3;
  expect(hp1, 1000, a, Action::INITIALIZE, 8);
  expect(hp2, 1000, b, Action::INITIALIZE, 3);
  a.request = {true, 1, 8};
  b.request = {true, 1, 3};
  expect(hp1, 1001, a, Action::APPLY, 8, 1);
  expect(hp2, 1001, b, Action::APPLY, 3, 1);
  a.receipt = {1, 2, 8};
  expect(hp1, 1002, a, Action::NORMAL);
  expect(hp2, 1002, b, Action::APPLY, 3, 1);
  b.receipt = {1, 2, 3};
  expect(hp2, 1003, b, Action::NORMAL);
  Episode excluded(0, false, false);
  expect(excluded, 1000, heating(), Action::NORMAL);  // Existing conservative lifecycle only.
}
static void initialize_before_strategy() {
  Episode ep(0, true, true);
  auto f = heating(Demand::WAIT_OT);
  f.technical_release = false;
  f.request = {true, 20, 17};
  expect(ep, 30000, f, Action::HOLD);
  f.technical_release = true;
  expect(ep, 60000, f, Action::INITIALIZE, 8);
  f.request = {true, 21, 17};
  expect(ep, 70000, f, Action::HOLD);  // No positive write while OT is absent.
  f.demand = Demand::HEAT;
  expect(ep, 70001, f, Action::HOLD);  // A decision made before OT returned is stale.
  f.request = {true, 22, 6};
  expect(ep, 70002, f, Action::APPLY, 6, 22);
  f.demand = Demand::WAIT_OT;
  f.receipt = {22, 2, 6};
  expect(ep, 70003, f, Action::STOP);  // No re-acquisition after regular demand.

  Episode inconsistent(0, true, false);
  f = heating();
  expect(inconsistent, 1000, f, Action::INITIALIZE, 8);
  f.request = {true, 1, 6};
  expect(inconsistent, 1001, f, Action::APPLY, 6, 1);
  f.request.level = 7;  // A generation must not name two different outputs.
  expect(inconsistent, 1002, f, Action::STOP);

  Episode high_generation(0, true, false);
  f = heating();
  expect(high_generation, 1000, f, Action::INITIALIZE, 8);
  f.request = {true, UINT32_MAX, 6};
  expect(high_generation, 1001, f, Action::APPLY, 6, UINT32_MAX);
  f.request = {true, 1, 7};
  expect(high_generation, 1002, f, Action::APPLY, 7, 1);

  Episode stale(0, true, false);
  f = heating();
  expect(stale, 1000, f, Action::INITIALIZE, 8);
  f.request = {true, 8, 6};
  expect(stale, 1001, f, Action::APPLY, 6, 8);
  f.request = {true, 7, 6};
  expect(stale, 1002, f, Action::HOLD);
  f.request = {true, 8, 6};
  f.receipt = {8, 2, 6};
  expect(stale, 1003, f, Action::HOLD);
  f.request = {true, 9, 6};
  expect(stale, 1004, f, Action::APPLY, 6, 9);
}
int main() {
  normal_handoff();
  zero_and_stop();
  deadlines();
  readback_and_protection();
  single_and_duo();
  initialize_before_strategy();
  std::puts("PASS: host-only resume policy scenarios");
}
