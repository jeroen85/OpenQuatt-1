"""Qualify warm restarts on the stock Q Duo image, with an independent ODU clock.

Run with PYTHONPATH pointing at the pinned openquatt-emulator checkout.
Only the private emulator flash is writable; no physical controller is used.
"""
import argparse
from functools import partial
from pathlib import Path
import re
import threading
from urllib.parse import urlencode

from scripts.native_spi import run as runner
from scripts.native_spi.dynamics import entity, near, value
from scripts.native_spi.lowflow import command_value
from scripts.native_spi.restart import PERSIST_MS, Restart, SETTING

OPERATION = "Heat pumps in operation"
RUNNING = {"duo": (1, 2), "hp1": (1,), "hp2": (2,)}


class WarmResume(Restart):
    settings = tuple(
        row for row in Restart.settings
        if row[1] not in ("Outside Temperature Source", "api_input_outside_temperature")
    ) + (
        ("select", "Outside Temperature Source", "Outdoor unit"),
        ("select", "Heating Control Mode", "Power House"),
        ("select", "Water Supply Source", "Local"),
        ("select", "Quatt Hybrid version", "V1.5"),
        ("select", "Power House response profile", "Responsive"),
    )

    def __init__(self, *args, running, reset_kind, **kwargs):
        super().__init__(*args, **kwargs)
        self.running = RUNNING[running]
        self.reset_kind = reset_kind
        self.idle = tuple(unit for unit in (1, 2) if unit not in self.running)
        self.settings_pending.append(("number", "Rated maximum house power", 6000 if self.idle else 15000))
        if self.idle:
            # Select the incumbent using a real, persistent operating choice.
            # Restore Auto before restart, so the idle unit is not kept out by
            # that choice during the actual overtake.
            self.settings_pending.extend((
                ("number", "Power House temperature reaction", 0),
                ("select", OPERATION, f"HP{self.running[0]} only"),
            ))
        else:
            self.settings_pending.append(("select", OPERATION, "Auto (Duo)"))
        for index in (0, 1):
            self.fleet.set_odu({"index": index, "profile": "V1.5"})
        self.fleet.set_environment({"outdoor_c": 2.0, "return_c": 30.0, "room_c": 19.0})
        self.log_offset = None
        self.auto_since = None
        self.result.update(running_units=list(self.running), reset_kind=reset_kind,
                           handoff_confirmations=[], admissions=[])

    def topology_ready(self, sample):
        fw = sample["firmware"]
        return (
            str(fw["mode"]).startswith(("CM2", "CM3"))
            and fw["ott_valid"] is True and fw["heat"] is True
            and fw["lowflow_fault"] is False
            and self.has_flow(sample)
            and all(self.heating(sample, unit - 1) for unit in self.running)
            and all(sample["odus"][unit - 1]["requested_level"] == 0
                    and near(sample["odus"][unit - 1]["frequency_hz"], 0, .5)
                    and near(fw["frequency_hz"][unit - 1], 0, .5)
                    for unit in self.idle)
        )

    def trigger(self, get):
        self.log_offset = (self.out / "serial.log").stat().st_size
        # The inherited sampler is independent of firmware uptime.
        self.handoff_worker = threading.Thread(target=self.sample_running_units,
                                               name="warm-resume-odu", daemon=True)
        self.handoff_worker.start()
        self.case = self.reset_kind
        try:
            super().trigger(get)
        finally:
            self.case = "running"  # Keep the actual OTT/OTB qualification enabled.

    def boot_log(self):
        if self.log_offset is None:
            return ""
        with (self.out / "serial.log").open("rb") as stream:
            stream.seek(self.log_offset)
            return stream.read().decode(errors="replace")

    def confirmations(self):
        return sorted(set(map(int, re.findall(
            r"HP([12]) regular target confirmed; boot initialization finished", self.boot_log()
        ))))

    def admissions(self):
        return sorted(set((int(unit), kind) for unit, kind in re.findall(
            r"HP([12]) boot initialization admitted \((live|planned)\)", self.boot_log()
        )))

    def observe(self, get):
        stage = self.result["stage"]
        if stage not in ("wait_before_restart", "verify_boot"):
            return super().observe(get)
        setting = value(get, "number", SETTING)
        if setting is None:
            return
        if not near(float(setting), self.result["setting"]):
            raise RuntimeError("Saved test setting changed")
        sample = self.sample(get)
        self.result["current"] = sample

        if stage == "wait_before_restart":
            if self.clock() - self.result["setting_confirmed_ms"] < PERSIST_MS:
                return
            if not self.topology_ready(sample):
                self.auto_since = None
                return
            mode = value(get, "select", OPERATION)
            if mode != "Auto (Duo)":
                if self.idle and mode == f"HP{self.running[0]} only":
                    get(entity("select", OPERATION) + "/set?" + urlencode({"option": "Auto (Duo)"}),
                        timeout=2, method="POST")
                return
            if self.auto_since is None:
                self.auto_since = self.clock()
                return
            if self.clock() - self.auto_since < 10000:
                return
            self.result["running_before"] = sample
            self.result["operation_before"] = mode
            self.trigger(get)
            return

        confirmations = self.confirmations()
        admissions = self.admissions()
        self.result["handoff_confirmations"] = confirmations
        self.result["admissions"] = admissions
        self.result["controller_ms_at_last_observation"] = self.clock()
        self.result["operation_after"] = value(get, "select", OPERATION)
        ready = (
            confirmations == list(self.running)
            and self.result["operation_after"] == "Auto (Duo)"
            and self.topology_ready(sample)
        )
        if ready:
            self.result.setdefault("first_regular_observed_ms", self.clock())
            if self.clock() - self.result["first_regular_observed_ms"] >= 20000:
                self.result["running_after"] = sample
                self.handoff_stop.set()
                self.result["stage"] = "complete"
        elif "first_regular_observed_ms" in self.result:
            raise RuntimeError("Ordinary heating lost in the verification window")
        elif self.clock() >= 150000:
            # Policy deadline is checked in firmware; allow observation lag.
            raise RuntimeError("No complete ordinary handoff observed after restart")

    def finalize(self, report):
        # Reuse the stock restart checks, including actual OTA partition and
        # bytes, instead of treating an OTA upload acknowledgement as a boot.
        self.case = "ota" if self.reset_kind == "ota" else "running"
        try:
            super().finalize(report)
        finally:
            self.case = "running"
        checks = self.result["checks"]
        before = self.result.get("requested", {})
        after = self.result.get("running_after", {})
        expected_kind = "live" if self.reset_kind == "hard" else "planned"
        admissions = self.admissions()
        checks["correct_reset_admission"] = (
            all((unit, expected_kind) in admissions for unit in self.running)
            and not any(kind != expected_kind for _, kind in admissions)
            and (expected_kind == "live" or not any(unit in self.idle for unit, _ in admissions))
        )
        checks["running_units_confirmed"] = self.confirmations() == list(self.running)
        observed = self.result.get("first_regular_observed_ms")
        checks["regular_mode_within_observation_window"] = (
            observed is not None and observed < 150000
            and str(after.get("firmware", {}).get("mode")).startswith(("CM2", "CM3"))
        )
        checks["auto_before_and_after"] = (
            self.result.get("operation_before") == self.result.get("operation_after") == "Auto (Duo)"
        )
        window = [
            row for row in report.get("writes", [])
            if before.get("odu_ms", float("inf")) <= row["at_ms"] <= after.get("guest_ms", -1)
            and not row.get("exception")
        ]
        stops = [row for row in window if row["unit"] in self.running
                 and (command_value(row, 1999) == 0 or command_value(row, 3999) == 0)]
        peer_starts = [row for row in window if row["unit"] in self.idle
                       and ((command_value(row, 1999) or 0) > 0
                            or (command_value(row, 3999) or 0) > 0)]
        pump = [row for row in window if command_value(row, 2015) == 50 or command_value(row, 2010) == 0]
        self.result.update(stop_commands_during_handoff=stops, idle_peer_commands=peer_starts,
                           pump_commands_during_handoff=pump)
        complete = bool(before and after) and report.get("peer", {}).get("write_history_complete") is True
        checks["odu_running_handoff"] = complete and not stops and checks["correct_reset_admission"]
        checks["idle_peer_not_started"] = complete and not peer_starts
        checks["no_boot_pump_off_or_maximum"] = complete and not pump
        samples = self.handoff_samples
        checks["odu_sampled_running_during_restart"] = bool(
            complete and len(samples) > 2
            and abs(samples[0]["odu_ms"] - before["odu_ms"]) <= 1000
            and abs(after["guest_ms"] - samples[-1]["odu_ms"]) <= 1000
            and all(0 <= b["odu_ms"] - a["odu_ms"] <= 1500 for a, b in zip(samples, samples[1:]))
            and all(all(row["frequency_hz"][unit - 1] > 3 for unit in self.running)
                    and all(row["frequency_hz"][unit - 1] <= .5 for unit in self.idle)
                    for row in samples)
        )
        if self.reset_kind == "software":
            transcript = self.boot_log()
            # The save message may precede the reset line but is after trigger.
            checks["controlled_restart_record_saved"] = "Controlled restart:" in transcript and "(saved)" in transcript


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path)
    parser.add_argument("--firmware-revision", required=True)
    parser.add_argument("--running", choices=tuple(RUNNING), default="duo")
    parser.add_argument("--reset", choices=("software", "hard", "ota"), default="software")
    parser.add_argument("--ota-image", type=Path)
    parser.add_argument("--ota-python", type=Path)
    parser.add_argument("--port-base", type=int, default=19460)
    parser.add_argument("--seconds", type=int, default=1100)
    args = parser.parse_args()
    runner.Restart = partial(WarmResume, running=args.running, reset_kind=args.reset)
    options = {}
    if args.reset == "ota":
        if args.ota_image is None or args.ota_python is None:
            parser.error("Warm OTA requires the matching application and ESPHome interpreter")
        # The pinned runner allocates OTA ports and verifies the app image for
        # case=ota, but enables OpenTherm only for case=running. Keep the
        # validated OTA inputs/ports, select the running fixture inside it.
        original_run_owned = runner.run_owned

        def run_owned_with_thermostat(*pos, **kw):
            if kw.get("restart_case") != "ota":
                raise RuntimeError("Unexpected emulator restart contract")
            kw["restart_case"] = "running"
            return original_run_owned(*pos, **kw)

        runner.run_owned = run_owned_with_thermostat
        options = dict(ota_image=args.ota_image.resolve(), ota_python=args.ota_python)
    elif args.ota_image or args.ota_python:
        parser.error("OTA options belong to --reset ota")
    return runner.run(
        args.firmware.resolve(), seconds=args.seconds, base=args.port_base,
        name=f"warm-resume-{args.reset}-{args.running}", network="ethernet", scenario="restart",
        restart_case="ota" if args.reset == "ota" else "running", backend="cosim",
        temperature=30.0, firmware_revision=args.firmware_revision,
        firmware_config="configs/heatpump_controller_q/duo.yaml", **options,
    )


if __name__ == "__main__":
    raise SystemExit(main())
