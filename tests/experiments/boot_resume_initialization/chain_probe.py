#!/usr/bin/env python3
"""Compare a source-based initialization trial with the existing Power House chain.

The production tree is never edited. Run in a full checkout; fixture peripherals
are not hardware and the actual Supervisory State tick is not executed here.
"""

from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))

from tests.support.cpp import compiler_command, COMPILE_TIMEOUT_SECONDS, RUN_TIMEOUT_SECONDS  # noqa: E402
from tests.support.firmware_runtime import write_firmware_runtime_methods  # noqa: E402
from tests.support.process import run_process  # noqa: E402

HERE = Path(__file__).resolve().parent
FIXTURE = ROOT / "tests/host/power_house/power_house_chain_test.cpp"


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise RuntimeError(f"Expected exactly one source anchor: {old[:100]!r}")
    return source.replace(old, new, 1)


def generate_trial(build):
    # Use the actual source-extraction helper used by the repository's tests.
    write_firmware_runtime_methods(ROOT, build)
    fixture = FIXTURE.read_text()
    fixture = replace_once(fixture, "int main() {", "int upstream_main() {")
    # Remove only boot-specific candidate prediction in this test fixture.
    start = fixture.index("    const bool pending_hp1 = oq_incident_manager.boot[0].pending(test_now_ms);")
    end = fixture.index("    dispatch_state = dispatch::observe_protection(", start)
    fixture = fixture[:start] + '''    for (bool first : {true, false}) {
      auto& pump = first ? input.hp1 : input.hp2;
      auto& service = first ? hp1_odu_defrost : hp2_odu_defrost;
      const unsigned hp = first ? 1U : 2U;
      const auto incident = oq_incident_manager.get_outputs(hp);
      const int previous = first ? hp1_last_applied_level : hp2_last_applied_level;
      service.cycle.observe_mode((first ? hp1_working_mode : hp2_working_mode).state, test_now_ms);
      service.cycle.observe_bit(0, test_now_ms);
      pump.candidate = oq_hp_candidate::candidate_state(incident, previous, oq_hp_operation::allows(hp));
      pump.candidate.minimum_off_ready = !oq_incident_manager.startup_inhibited(hp);
      pump.levels[8] = {true, true, true, 3000.0f, 900.0f, 52};
      pump.levels[kHouseLevel] = {true, true, true, kSingleHeatW, 1800.0f, kHouseFrequencyHz};
    }
''' + fixture[end:]
    (build / "normal_power_house_fixture.inc").write_text(fixture)

    actuator = build / "oq_thermal_actuator_methods.inc"
    source = actuator.read_text()
    # Extract the ordinary state initialization from the actual dev actuator;
    # do not invoke the old adoption policy to seed the new trial.
    start = source.index("  void resume_boot_cycle_(bool hp1, bool inputs_ready, uint32_t now) {")
    first = source.index("    // This is continuation, not a new start", start)
    last = source.index("\n  }", first)
    seed = source[first:last]
    (build / "seed_existing_cycle.inc").write_text(
        "inline void seed_existing_cycle(bool hp1, int level, uint32_t now) {\n" + seed
        + "\n    id(oq_heat_last_loop_ms) = 0;\n}\n"
    )
    # Remove the old actuator's temporary hold in the experiment only. Keep
    # the real defrost, incident, frequency, start/stop and physical write code.
    first = source.index("    oq_boot_resume_runtime::update(is_hp1);", last)
    end = source.index("    const auto& raw = is_hp1 ? oq_sources::hp1", first)
    source = source[:first] + source[end:]
    first = source.index("    // Use live time: the tick snapshot can predate adoption", first)
    end = source.index("    const bool safety_stop =", first)
    source = source[:first] + source[end:]
    source = replace_once(source,
        "cycle.request_mode_code == 1 || was_cooling)) ||\n        (boot_hold && (boot_safety.abort || !boot_safety.ready));",
        "cycle.request_mode_code == 1 || was_cooling));")
    first = source.index("    // Unknown defrost/oil-return tails are reconstructed")
    end = source.index("    if (defrost->cycle.telemetry_fault", first)
    actuator.write_text(source[:first] + source[end:])


def build_and_run(source, build, name):
    binary = build / name
    command = compiler_command("-I", str(ROOT), "-I", str(ROOT / "openquatt"), "-I", str(build))
    run_process([*command, str(source), "-o", str(binary)], cwd=ROOT, check=True,
                timeout=COMPILE_TIMEOUT_SECONDS)
    run_process([str(binary)], cwd=ROOT, check=True, timeout=RUN_TIMEOUT_SECONDS)


def main():
    with tempfile.TemporaryDirectory(prefix="oq-resume-chain-") as temp:
        build = Path(temp)
        write_firmware_runtime_methods(ROOT, build)
        build_and_run(FIXTURE, build, "baseline")
        print("PASS: unmodified Power House chain", flush=True)
        generate_trial(build)
        build_and_run(HERE / "chain_probe.cpp", build, "trial")


if __name__ == "__main__":
    main()
