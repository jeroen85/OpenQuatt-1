"""Qualify a controlled warm restart on the stock Q Duo image.

Run with PYTHONPATH pointing at the pinned openquatt-emulator checkout.
The emulator owns the flash copy, network and simulated ODUs. This scenario
does not contact or flash a physical controller.
"""
import argparse
from pathlib import Path
import re

from scripts.native_spi import run as runner
from scripts.native_spi.dynamics import near, value
from scripts.native_spi.lowflow import command_value
from scripts.native_spi.restart import Restart, SETTING


class WarmResume(Restart):
    # Use ordinary sources that can return after reset without replaying API
    # input caches. The selected room temperature, setpoint and permission
    # still have to arrive over the actual virtual OpenTherm interface.
    settings = tuple(
        row for row in Restart.settings
        if row[1] not in ("Outside Temperature Source", "api_input_outside_temperature")
    ) + (
        ("select", "Outside Temperature Source", "Outdoor unit"),
        ("select", "Heating Control Mode", "Power House"),
        ("select", "Water Supply Source", "Local"),
        ("select", "Quatt Hybrid version", "V1.5"),
        ("number", "Rated maximum house power", 15000),
        ("select", "Power House response profile", "Responsive"),
    )

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        for index in (0, 1):
            self.fleet.set_odu({"index": index, "profile": "V1.5"})
        self.fleet.set_environment({"outdoor_c": 2.0, "return_c": 30.0, "room_c": 19.0})
        self.log_offset = None
        self.result["handoff_confirmations"] = []

    def trigger(self, get):
        before = self.result["running_before"]
        if not str(before["firmware"]["mode"]).startswith(("CM2", "CM3")):
            raise RuntimeError("Precondition: both units must be in ordinary heating before restart")
        self.log_offset = (self.out / "serial.log").stat().st_size
        super().trigger(get)

    def confirmations(self):
        if self.log_offset is None:
            return []
        with (self.out / "serial.log").open("rb") as stream:
            stream.seek(self.log_offset)
            log = stream.read().decode(errors="replace")
        return sorted(set(map(int, re.findall(
            r"HP([12]) regular target confirmed; boot initialization finished", log
        ))))

    def observe(self, get):
        if self.result["stage"] != "verify_boot":
            return super().observe(get)
        setting = value(get, "number", SETTING)
        if setting is None:
            return
        if not near(float(setting), self.result["setting"]):
            raise RuntimeError("Saved test setting missing after restart")
        # A warm ODU can still be spinning while firmware remains in boot
        # acquisition. Do not finish the ordinary Restart fixture too early.
        sample = self.sample(get)
        self.result["current"] = sample
        fw = sample["firmware"]
        confirmations = self.confirmations()
        self.result["handoff_confirmations"] = confirmations
        self.result["controller_ms_at_last_observation"] = self.clock()
        ready = (
            confirmations == [1, 2]
            and str(fw["mode"]).startswith(("CM2", "CM3"))
            and fw["ott_valid"] is True and fw["heat"] is True
            and fw["lowflow_fault"] is False
            and self.has_flow(sample)
            and all(self.heating(sample, index) for index in (0, 1))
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
            # 120 s policy deadline plus observation/startup margin. The
            # controller's own absolute timer is covered by host tests.
            raise RuntimeError("No complete ordinary handoff observed after restart")

    def finalize(self, report):
        super().finalize(report)
        checks = self.result["checks"]
        before = self.result.get("requested", {})
        after = self.result.get("running_after", {})
        checks["both_regular_targets_confirmed"] = self.confirmations() == [1, 2]
        observed = self.result.get("first_regular_observed_ms")
        checks["regular_mode_within_observation_window"] = (
            observed is not None and observed < 150000
            and str(after.get("firmware", {}).get("mode")).startswith(("CM2", "CM3"))
        )
        window = [
            row for row in report.get("writes", [])
            if before.get("odu_ms", float("inf")) <= row["at_ms"] <= after.get("guest_ms", -1)
            and not row.get("exception")
        ]
        unexpected = [row for row in window if command_value(row, 2015) == 50
                      or command_value(row, 2010) == 0]
        self.result["pump_commands_during_handoff"] = unexpected
        checks["no_boot_pump_off_or_maximum"] = (
            bool(before and after) and not unexpected
            and report.get("peer", {}).get("write_history_complete") is True
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path)
    parser.add_argument("--firmware-revision", required=True)
    parser.add_argument("--port-base", type=int, default=19460)
    parser.add_argument("--seconds", type=int, default=1100)
    args = parser.parse_args()
    runner.Restart = WarmResume
    return runner.run(
        args.firmware.resolve(), seconds=args.seconds, base=args.port_base,
        name="warm-resume", network="ethernet", scenario="restart", restart_case="running",
        backend="cosim", temperature=30.0, firmware_revision=args.firmware_revision,
        firmware_config="configs/heatpump_controller_q/duo.yaml",
    )


if __name__ == "__main__":
    raise SystemExit(main())
