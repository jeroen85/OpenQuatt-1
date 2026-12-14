#!/usr/bin/env python3
"""Compile selected actual dev helpers and a minimal CM counterfactual.

This is not a full runtime fixture. It neither edits the source headers nor
builds firmware. Run from a checkout with the usual C++17 host compiler.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
CONTROL = ROOT / "openquatt/includes/control"


def block(file, signature):
    source = (CONTROL / file).read_text()
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for end in range(opening, len(source)):
        depth += (source[end] == "{") - (source[end] == "}")
        if depth == 0:
            end += 1
            return source[start:end + (source[end:end + 1] == ";")]
    raise RuntimeError(f"Unclosed block: {signature}")


def namespace(name, file, signatures):
    return f"namespace {name} {{\n" + "\n".join(block(file, s) for s in signatures) + "\n}\n"


def main():
    cm = namespace("oq_hp_supervisory", "oq_hp_supervisory_logic.h", [
        "inline int recovered_heating_mode(", "struct HeatingModeInputs", "struct HeatingModeDecision",
        "inline HeatingModeDecision decide_heating_mode(",
    ])
    # Counterfactual only: one normal, physical continuation fact. The caller
    # must derive it from verified running heating, flow, technical permission,
    # no mandatory preflow/stop, and current safety evidence. Do not copy this
    # into firmware before proving the preceding real supervisory branches.
    replacement = cm.replace("namespace oq_hp_supervisory", "namespace candidate_cm")
    anchor = "bool boiler_assist_enabled = false;"
    assert replacement.count(anchor) == 1
    replacement = replacement.replace(anchor, anchor + "\n  bool continuing_verified_heating = false;")
    anchor = '    return HeatingModeDecision{1, 2, false, "heating request waiting for CM1 hold"};'
    assert replacement.count(anchor) == 1
    replacement = replacement.replace(anchor, """    if ((inputs.current_mode == 0 || inputs.current_mode == 1) && inputs.hp_available &&
        inputs.continuing_verified_heating)
      return HeatingModeDecision{2, -1, false, "confirmed circulation already heating"};
""" + anchor)
    helpers = cm + replacement
    helpers += namespace("oq_supervisory_state", "oq_supervisory_state_logic.h", ["inline bool start_heating_preflow("])
    helpers += namespace("oq_curve", "oq_heating_curve_logic.h", ["inline int pick_single_owner("])
    helpers += namespace("oq_request", "oq_thermal_request_logic.h", [
        "inline bool min_runtime_window_active(", "inline bool min_runtime_hold_required(",
    ])
    helpers += namespace("oq_hp_candidate", "oq_hp_candidate_logic.h", ["inline bool may_serve_candidate(bool"])
    source = '#include <cassert>\n#include <cstdint>\n#include <cstdio>\n' + helpers + r'''
#include "openquatt/includes/control/oq_hp_restart_guard.h"
int main() {
  // With a real active unit, the first preflow helper does not request CM1.
  // Yet the later ordinary heating-mode decision still starts it.
  assert(!oq_supervisory_state::start_heating_preflow(true, false, true, 0, 0, 2));
  oq_hp_supervisory::HeatingModeInputs original{};
  original.base_target = 2;
  original.hp_available = true;
  auto before = oq_hp_supervisory::decide_heating_mode(original);
  assert(before.desired_mode == 1 && before.start_cm1_for_mode == 2);
  candidate_cm::HeatingModeInputs alternative{};
  alternative.base_target = 2;
  alternative.hp_available = true;
  auto cold = candidate_cm::decide_heating_mode(alternative);
  assert(cold.desired_mode == 1 && cold.start_cm1_for_mode == 2);
  alternative.continuing_verified_heating = true;
  auto warm = candidate_cm::decide_heating_mode(alternative);
  assert(warm.desired_mode == 2 && warm.start_cm1_for_mode == -1);
  alternative.hp_available = false;
  assert(candidate_cm::decide_heating_mode(alternative).desired_mode == 1);
  alternative.hp_available = true;
  alternative.base_target = 1;
  assert(candidate_cm::decide_heating_mode(alternative).flow_interlock_hold);
  alternative.base_target = 4;
  assert(candidate_cm::decide_heating_mode(alternative).start_cm1_for_mode == 4);
  alternative.base_target = 2;
  alternative.cm3_fallback_handover_wait = true;
  assert(candidate_cm::decide_heating_mode(alternative).desired_mode == 3);

  // Ordinary candidates already keep a verified positive previous level;
  // an idle peer needs the regular availability AND minimum-off release.
  assert(oq_hp_candidate::may_serve_candidate(false, false, 8, false));
  assert(!oq_hp_candidate::may_serve_candidate(true, true, 8, true));
  assert(!oq_hp_candidate::may_serve_candidate(true, false, 0, false));
  assert(oq_curve::pick_single_owner(true, 0, true, false, false) == 1);
  assert(oq_curve::pick_single_owner(true, 0, false, true, true) == 2);
  // Final request F0 is different from a raw demand of zero during min-run.
  assert(oq_request::min_runtime_window_active(61000, 60000, 300000));
  assert(oq_request::min_runtime_hold_required(0, false, true, 8, true));
  assert(!oq_request::min_runtime_hold_required(0, true, true, 8, true));
  oq_hp_restart_guard::Policy guard;
  assert(guard.configure(300000, 15000));
  assert(guard.restore_credit(0, false));
  assert(!guard.can_start(60000));
  for (uint32_t t = 60000; t <= 360000; t += 10000) guard.observe_stopped(t);
  assert(guard.can_start(360000));
  guard.invalidate();
  assert(!guard.can_start(360000));
  std::puts("PASS: selected dev helpers and non-firmware CM counterfactual");
}
'''
    with tempfile.TemporaryDirectory(prefix="oq-resume-dev-") as temp:
        cpp = Path(temp) / "probe.cpp"
        exe = Path(temp) / "probe"
        cpp.write_text(source)
        subprocess.run(shlex.split(os.environ.get("CXX", "c++")) + [
            "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
            "-fno-sanitize-recover=all", "-I", str(ROOT), str(cpp), "-o", str(exe),
        ], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
