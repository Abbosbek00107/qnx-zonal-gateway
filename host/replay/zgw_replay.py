#!/usr/bin/env python3
"""Feed CAN traffic into the QNX target's virtual buses.

    zgw_replay.py sim                     # simulated vehicle, chassis bus, forever
    zgw_replay.py sim --duration 30 -v    # 30 s, print every frame
    zgw_replay.py log drive.log           # replay a candump -l log with original timing
    zgw_replay.py log drive.log --map can0=0,can1=1 --speed 2 --loop

The simulator drives a repeating 60 s cycle (accelerate, cruise, brake, turn,
emergency stop) and emits every chassis message at its nominal period from
config/routes.conf, with E2E counter + checksum on protected messages - the
same traffic a front zone would put on the bus.

The car is a plug-in hybrid: it drives electric (EV), starts the engine for
high power demand (Hybrid) and, below 25 % battery, lets the engine recharge
the battery (EngineCharging). Cabin: the driver opens the door, gets in and
buckles up before the first drive; the dashboard can then open a door or
unbuckle a belt at any time (SIM_CONTROL file, read twice a second).

Two more dashboard scenarios: "parked" (stop, P, READY off, the driver gets
out and walks away) and "crash" (the airbag unit reports a frontal crash and
the car comes to a stop). Leaving either one restarts the getting-in sequence
(a key cycle), which is also what clears a crash in the body controller.

Private logs: keep them in data/private/ (gitignored). Never commit OEM data.
"""
from __future__ import annotations

import argparse
import json
import math
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from zgw.dbc import Database, e2e_protect  # noqa: E402
from zgw.target import DBC_PATH, SIM_CONTROL, load_routes, target_ip  # noqa: E402
from zgw.wire import BUS_CHASSIS, Frame, Sender, parse_candump_line  # noqa: E402

TICK = 0.010  # 10 ms simulation step

# (t_end, target_speed_kmh, brake_bar, steering_deg) - piecewise drive cycle
CYCLE = [
    (12, 80, 0, 0),
    (25, 80, 0, 8),
    (30, 30, 40, 0),
    (40, 30, 0, 90),
    (50, 60, 0, 0),
    (58, 0, 120, 0),
    (60, 0, 25, 0),
]
GEAR_SPEEDS = [0, 15, 30, 50, 70, 95, 300]
WHEELS = ("FL", "FR", "RL", "RR")
TYRE_BAR = {"FL": 2.3, "FR": 2.3, "RL": 2.4, "RR": 2.4}  # cold pressures
BATTERY_KWH = 40.0  # plug-in hybrid: battery + fuel tank


class Vehicle:
    def __init__(self, leak: str | None = None, control: bool = False) -> None:
        self.t = 0.0
        self.speed = 0.0
        self.steer = 0.0
        self.steer_rate = 0.0
        self.brake = 0.0
        self.throttle = 0.0
        self.coolant = 20.0
        self.fuel = 68.0
        self.soc = 70.0
        self.power = 0.0  # motor kW, negative = regenerative braking
        self.engine_charging = False  # hybrid: engine recharges a low battery
        self.tyre_temp = 18.0
        self.pressure = dict(TYRE_BAR)
        self.leak = leak  # wheel with a slow puncture (cluster warning demo)
        self.hybrid_mode = 0  # 0 EV, 1 Hybrid, 2 EngineCharging
        # cabin, as asked for by the dashboard (see apply_control)
        self.control = {"doors": [], "driver_belt": True, "passenger": False,
                        "parked": False, "crash": False}
        self.control_mtime = 0.0
        self.use_control = control  # only when started by the dashboard (--control)
        self.t0 = 0.0  # start of the current getting-in sequence (key cycle)
        self.park_t: float | None = None  # when the parked car came to a stop

    def step(self, dt: float) -> None:
        self.t += dt
        tc = max(0.0, self.t - self.t0 - 3.0) % CYCLE[-1][0]
        target, brake, steer = next((s, b, st) for end, s, b, st in CYCLE if tc < end)
        if steer == 8:  # gentle lane-keeping weave while cruising
            steer = 8 * math.sin(2 * math.pi * tc / 6)
        if self.control["crash"]:  # impact: hard stop, then stand still
            target, brake, steer = 0, 150 if self.speed > 0.5 else 30, 0
        elif self.control["parked"]:
            target, brake, steer = 0, 80, 0
            # stop first, and after a key cycle (e.g. Park right after Crash) let READY
            # come on once, so the body controller sees the new key cycle
            if self.speed < 0.5 and self.park_t is None and self.t - self.t0 >= 1.5:
                self.park_t = self.t
        elif self.gear_lever != 3:  # getting in: foot on the brake until D is selected
            target, brake, steer = 0, 30, 0

        if brake > 0:
            decel = brake * 0.12  # km/h per s per bar (roughly 0.9 g at 120 bar)
            self.speed = max(target if target else 0.0, self.speed - decel * dt)
            self.throttle = 0.0
        else:
            err = target - self.speed
            accel = max(min(err * 0.8, 9.0), -4.0)
            self.speed = max(0.0, self.speed + accel * dt)
            self.throttle = max(0.0, min(100.0, 15 + err * 4)) if err > 0.5 else 8.0
        self.brake += (brake - self.brake) * min(1.0, dt * 8)

        new_steer = self.steer + (steer - self.steer) * min(1.0, dt * 2.5)
        self.steer_rate = (new_steer - self.steer) / dt
        self.steer = new_steer
        self.coolant = min(90.0, self.coolant + dt * 0.5)

        # powertrain: traction power from throttle, regeneration from braking
        target_kw = self.throttle * 0.9 if self.brake < 2 else -min(60.0, self.brake * 0.8) * (self.speed > 5)
        self.power += (target_kw - self.power) * min(1.0, dt * 3)
        self.soc = min(100.0, max(5.0, self.soc - self.power * dt / 3600 / BATTERY_KWH * 100))
        # plug-in hybrid, charge-sustaining: below 25 % the engine charges the
        # battery back to 60 % (hysteresis), burning a little more fuel
        if self.soc < 25.0:
            self.engine_charging = True
        elif self.soc > 60.0:
            self.engine_charging = False
        if self.engine_charging:
            self.soc = min(100.0, self.soc + 40.0 * dt / 3600 / BATTERY_KWH * 100)
        # engine runs to charge, or to help when the driver asks for a lot of power
        self.hybrid_mode = 2 if self.engine_charging else 1 if self.power > 45 else 0
        if self.hybrid_mode:
            self.fuel = max(5.0, self.fuel - dt * 0.004)
        # tyres warm up with speed; pressure follows temperature
        self.tyre_temp += (18 + self.speed * 0.15 - self.tyre_temp) * dt / 60
        for w in WHEELS:
            base = TYRE_BAR[w] + (self.tyre_temp - 18) * 0.004
            if w == self.leak:
                self.pressure[w] = max(1.2, self.pressure[w] - 0.02 * dt)
            else:
                self.pressure[w] = base

    def apply_control(self) -> None:
        """Pick up door / belt changes the dashboard wrote to SIM_CONTROL."""
        if not self.use_control:
            return
        try:
            mtime = SIM_CONTROL.stat().st_mtime_ns
            if mtime != self.control_mtime:
                new = json.loads(SIM_CONTROL.read_text())
                if not isinstance(new, dict) or not isinstance(new.get("doors", []), list):
                    return
                self.control_mtime = mtime  # only after a successful parse
                before = dict(self.control)
                self.control.update({k: new[k] for k in self.control if k in new})
                # leaving "parked" or "crash" = key cycle: get in and start again
                if (before["parked"] and not self.control["parked"]) or \
                        (before["crash"] and not self.control["crash"]):
                    self.t0, self.park_t = self.t, None
        except (OSError, ValueError):
            pass

    def since_stop(self) -> float | None:
        """Seconds since the parked car stopped, None if not parked."""
        return self.t - self.park_t if self.control["parked"] and self.park_t is not None else None

    def cabin(self) -> tuple[dict[str, int], dict[str, int]]:
        """Door and seat-belt switches. Getting in: driver door open for the
        first 2 s, belt buckled at 2.5 s, drive (gear D) from 3 s. Getting
        out (parked): belt off after 1 s, driver door open from 1.5 to 3.5 s."""
        doors = {w: int(w in self.control["doors"]) for w in WHEELS}
        doors["Tailgate"] = int("Tailgate" in self.control["doors"])
        belt = self.control["driver_belt"]
        s, out = self.t - self.t0, self.since_stop()
        if s < 2.0 or (out is not None and 1.5 <= out < 3.5):
            doors["FL"] = 1
        if s < 2.5 or (out is not None and out >= 1.0):
            belt = False
        passenger = self.control["passenger"]  # occupied but not buckled
        return ({f"Door{k}" if k in WHEELS else k: v for k, v in doors.items()},
                {"DriverBelt": int(belt), "PassengerBelt": 0, "PassengerOccupied": int(passenger)})

    @property
    def gear_lever(self) -> int:
        """0 P, 1 R, 2 N, 3 D: P for the first 3 s of a key cycle and when parked."""
        return 0 if self.t - self.t0 < 3.0 or self.since_stop() is not None else 3

    @property
    def ready(self) -> int:
        out = self.since_stop()
        return 0 if self.t - self.t0 < 1.0 or (out is not None and out >= 1.0) else 1

    @property
    def gear(self) -> int:
        return 0 if self.speed < 0.5 else next(i for i, v in enumerate(GEAR_SPEEDS) if self.speed <= v)

    @property
    def rpm(self) -> float:
        if self.gear == 0:
            return 800.0
        lo, hi = GEAR_SPEEDS[self.gear - 1], GEAR_SPEEDS[self.gear]
        return 1200 + 3000 * (self.speed - lo) / max(1, min(hi, 120) - lo)

    def signals(self) -> dict[str, dict[str, float]]:
        v = self.speed
        doors, srs = self.cabin()
        yaw = self.steer / 500.0  # inner/outer wheel speed difference in turns
        return {
            "ESC_Brake": {
                "BrakePressure": self.brake,
                "BrakePedal": 1 if self.brake > 2 else 0,
                "AbsActive": 1 if self.brake > 90 and v > 10 else 0,
            },
            "EPS_Steering": {"SteeringAngle": self.steer, "SteeringRate": self.steer_rate},
            "ESC_WheelSpeeds": {
                "WheelSpeedFL": v * (1 - yaw), "WheelSpeedFR": v * (1 + yaw),
                "WheelSpeedRL": v * (1 - yaw), "WheelSpeedRR": v * (1 + yaw),
            },
            "ECM_Vehicle": {
                "VehicleSpeed": v, "EngineRPM": self.rpm,
                "Throttle": self.throttle, "Gear": self.gear,
            },
            "ECM_Engine": {"CoolantTemp": self.coolant, "FuelLevel": self.fuel, "OutsideTemp": 31.0},
            "VCU_Powertrain": {
                "GearLever": self.gear_lever, "Ready": self.ready,
                "BatterySOC": self.soc, "RangeEV": self.soc * 1.65, "RangeFuel": self.fuel * 5.4,
                "MotorPower": self.power, "HybridMode": self.hybrid_mode,
            },
            "SRS_Status": srs,
            "SRS_Crash": {"CrashDetected": int(self.control["crash"]),
                          "CrashType": 1 if self.control["crash"] else 0},
            "ZCU_DoorStatus": doors,
            "TPMS_Status": {
                **{f"Pressure{w}": self.pressure[w] for w in WHEELS},
                **{f"Temp{w}": self.tyre_temp for w in WHEELS},
            },
        }


def run_sim(sender: Sender, args: argparse.Namespace) -> None:
    db = Database(DBC_PATH)
    routes = {cid: r for cid, r in load_routes().items() if r["src"] == BUS_CHASSIS}
    car = Vehicle(leak=args.leak, control=args.control)
    # only the messages this simulated front zone owns (e.g. VCU_DriveMode comes from QNX)
    owned = set(car.signals())
    routes = {cid: r for cid, r in routes.items() if db.messages[cid].name in owned}
    counters = {cid: 0 for cid in routes}
    next_due = {cid: 0.0 for cid in routes}
    start = time.monotonic()
    tick = 0
    print(f"simulating vehicle -> {sender.addr[0]}:{sender.addr[1]}  "
          f"({len(routes)} chassis messages, Ctrl-C to stop)")

    while args.duration == 0 or car.t < args.duration:
        car.step(TICK)
        if tick % 50 == 0:
            car.apply_control()
        sig = car.signals()
        batch = []
        for cid, r in routes.items():
            if car.t + 1e-9 < next_due[cid]:
                continue
            next_due[cid] += r["period_ms"] / 1000.0
            msg = db.messages[cid]
            data = msg.encode(sig[msg.name])
            if r["e2e"]:
                data = e2e_protect(cid, data, counters[cid])
                counters[cid] = (counters[cid] + 1) & 0xF
            batch.append(Frame(cid, data, bus=BUS_CHASSIS))
        if batch:
            sender.send(batch)
            if args.verbose:
                for f in batch:
                    print(f"{car.t:8.3f}  {f}")
        tick += 1
        if not args.verbose and tick % 100 == 0:
            print(f"\r t={car.t:6.1f}s  speed={car.speed:5.1f} km/h  brake={car.brake:5.1f} bar  "
                  f"steer={car.steer:6.1f} deg  frames={sender.sent}", end="", flush=True)
        # absolute schedule: no drift from processing time
        delay = start + tick * TICK - time.monotonic()
        if delay > 0:
            time.sleep(delay)
    print()


def run_log(sender: Sender, args: argparse.Namespace) -> None:
    bus_map = {}
    for item in filter(None, args.map.split(",")):
        name, _, bus = item.partition("=")
        bus_map[name] = int(bus)
    frames = [f for line in open(args.file, encoding="utf-8", errors="replace")
              if (f := parse_candump_line(line, bus_map))]
    if not frames:
        raise SystemExit(f"{args.file}: no candump frames found")
    span = frames[-1].ts - frames[0].ts
    print(f"replaying {len(frames)} frames ({span:.1f} s) x{args.speed} -> {sender.addr[0]}")
    while True:
        t0, w0 = frames[0].ts, time.monotonic()
        batch: list[Frame] = []
        for f in frames:
            due = w0 + (f.ts - t0) / args.speed
            if due - time.monotonic() > 0.002 and batch:
                sender.send(batch)
                batch = []
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            batch.append(f)
        if batch:
            sender.send(batch)
        print(f"sent {sender.sent} frames")
        if not args.loop:
            break


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--target", help="QNX target IP (default: auto-detect)")
    sub = p.add_subparsers(dest="mode", required=True)
    s = sub.add_parser("sim", help="simulated vehicle")
    s.add_argument("--duration", type=float, default=0, help="seconds, 0 = forever")
    s.add_argument("-v", "--verbose", action="store_true")
    s.add_argument("--control", action="store_true",
                   help="follow door/belt/park/crash changes from the dashboard (SIM_CONTROL file)")
    s.add_argument("--leak", choices=["FL", "FR", "RL", "RR"],
                   help="slow puncture on one tyre (TPMS warning demo)")
    lg = sub.add_parser("log", help="replay a candump -l log file")
    lg.add_argument("file")
    lg.add_argument("--map", default="can0=0,vcan0=0,can1=1,vcan1=1", help="iface=bus,...")
    lg.add_argument("--speed", type=float, default=1.0)
    lg.add_argument("--loop", action="store_true")
    args = p.parse_args()

    sender = Sender(args.target or target_ip())
    try:
        (run_sim if args.mode == "sim" else run_log)(sender, args)
    except KeyboardInterrupt:
        print(f"\nstopped after {sender.sent} frames")
    finally:
        sender.close()


if __name__ == "__main__":
    main()
