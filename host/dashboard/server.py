#!/usr/bin/env python3
"""ZGW dashboard - live view and head-unit controls for the QNX zonal gateway.

    python3 host/dashboard/server.py            # then open http://localhost:8080
    python3 host/dashboard/server.py --no-sim   # don't start the vehicle simulator

What it does
  * receives telemetry datagrams from zgw-telemetry on the QNX target (UDP 29537)
  * decodes CAN frames with the project DBC and streams everything to the
    browser (Server-Sent Events, 10 Hz)
  * acts as the head unit: HVAC / audio controls become HU_HvacRequest /
    HU_AudioRequest frames on the comfort bus
  * demo controls: vehicle simulator, CPU overload, gateway mode, fault
    injection (crash / hang) and IDS attack scenarios

Standard library only.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import signal
import socket
import subprocess
import sys
import threading
import time
from collections import deque
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HOST_DIR))

from zgw.dbc import Database  # noqa: E402
from zgw.target import DBC_PATH, ROOT, SIM_CONTROL, target_ip  # noqa: E402
from zgw.wire import BUS_COMFORT, Frame, Sender  # noqa: E402

STATIC = Path(__file__).resolve().parent / "static"
TELEMETRY_PORT = 29537
HISTORY = 600  # samples (60 s at 10 Hz)
CABIN_DEFAULT = {"doors": [], "driver_belt": True, "passenger": False, "parked": False, "crash": False}
ATTACKS = {"spoof-speed", "spoof-speed-smart", "replay", "flood", "unknown", "hu-brake",
           "hmi-raw-brake", "hmi-flood", "fake-crash"}


class State:
    """Latest decoded snapshot + short history, shared between threads."""

    def __init__(self, db: Database) -> None:
        self.db = db
        self.lock = threading.Lock()
        self.snapshot: dict = {}
        self.last_rx = 0.0
        self.signals: dict[str, dict[str, float]] = {}
        self.rear: dict[str, float] = {}
        self.alerts: deque = deque(maxlen=60)
        self.history: deque = deque(maxlen=HISTORY)
        self.prev_gw: dict | None = None
        self.events: deque = deque(maxlen=20)  # dashboard actions, shown in the UI

    @staticmethod
    def _interval(prev: dict | None, cur: dict) -> tuple[float | None, float | None]:
        """Latency over the last interval: (avg_us, p99_us) from cumulative counters."""
        if prev is None or cur["fwd"] < prev["fwd"]:  # first sample or stats reset
            return None, None
        n = cur["fwd"] - prev["fwd"]
        if n <= 0:
            return None, None
        total = cur["sum_us"] - prev["sum_us"]  # exact cumulative sums, not rounded averages
        hist = [c - p for c, p in zip(cur["hist"], prev["hist"])]
        target, seen, p99 = n * 0.99, 0, None
        for b, count in enumerate(hist):
            seen += count
            if seen >= target:
                p99 = float(2 << b)
                break
        return max(total / n, 1.0), p99

    def update(self, snap: dict) -> None:
        signals: dict[str, dict[str, float]] = {}
        rear: dict[str, float] = {}
        for bus, cid, hexdata, _count in snap.get("frames", []):
            msg = self.db.messages.get(cid)
            if msg is None:
                continue
            values = msg.decode(bytes.fromhex(hexdata))
            if bus == 2:
                rear.update({f"{msg.name}.{k}": v for k, v in values.items()})
            elif msg.name not in signals or bus == 0:
                signals[msg.name] = values
        with self.lock:
            gw = snap.get("gw")
            sample = {"t": time.time()}
            if gw:
                for dom in ("safety", "comfort"):
                    avg, p99 = self._interval(self.prev_gw and self.prev_gw[dom], gw[dom])
                    sample[dom] = {"avg": avg, "p99": p99}
                self.prev_gw = gw
            self.history.append(sample)
            for a in snap.get("alerts", []):
                self.alerts.appendleft(a)
            self.snapshot = snap
            self.signals = signals
            self.rear = rear
            self.last_rx = time.time()

    def view(self) -> dict:
        with self.lock:
            snap = dict(self.snapshot)
            snap.pop("frames", None)
            return {
                "connected": time.time() - self.last_rx < 1.5,
                "snap": snap,
                "signals": self.signals,
                "rear": self.rear,
                "alerts": list(self.alerts),
                "history": list(self.history)[-300:],
                "events": list(self.events),
            }

    def event(self, text: str) -> None:
        with self.lock:
            self.events.appendleft({"t": time.time(), "text": text})


def telemetry_listener(state: State, hu: "HeadUnit") -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", TELEMETRY_PORT))
    while True:
        data, _ = sock.recvfrom(65535)
        try:
            state.update(json.loads(data))
            hu.sync(state.signals)
        except (ValueError, KeyError, TypeError) as exc:
            print(f"bad telemetry datagram: {exc}", file=sys.stderr)


class HeadUnit:
    """Comfort-bus node: turns UI settings into HU_* request frames.

    There can be a second head unit (the Android app via zgw-hmi-bridge), so the
    settings shown here follow the last HU_* request seen on the bus.
    """

    SYNC_HOLDOFF_S = 0.6  # ignore the bus briefly after a local change

    def __init__(self, db: Database, sender: Sender) -> None:
        self.db, self.sender = db, sender
        self.hvac = {"TargetTemp": 22.0, "FanLevel": 3, "AcOn": 1, "Recirc": 0, "AirMode": 0}
        self.audio = {"Volume": 12, "Mute": 0, "SpeedComp": 1, "Source": 1, "Bass": 0, "Treble": 0}
        self.local_change = 0.0

    def sync(self, signals: dict[str, dict[str, float]]) -> None:
        if time.time() - self.local_change < self.SYNC_HOLDOFF_S:
            return
        for name, target in (("HU_HvacRequest", self.hvac), ("HU_AudioRequest", self.audio)):
            for k, v in signals.get(name, {}).items():
                if k in target:
                    target[k] = v

    def set(self, kind: str, values: dict) -> dict:
        self.local_change = time.time()
        target, msg_name, cid = (
            (self.hvac, "HU_HvacRequest", 0x310) if kind == "hvac" else (self.audio, "HU_AudioRequest", 0x330)
        )
        msg = self.db[msg_name]
        for k, v in values.items():
            if k in target and k in msg.signals:
                try:
                    f = float(v)
                except (TypeError, ValueError):
                    continue
                if math.isfinite(f):
                    target[k] = f
        self.sender.send([Frame(cid, msg.encode(target), bus=BUS_COMFORT)])
        return dict(target)


class Actions:
    """Demo controls that run host tools or commands on the target."""

    def __init__(self, state: State, ip: str) -> None:
        self.state, self.ip = state, ip
        self.sim: subprocess.Popen | None = None
        self.sim_lock = threading.Lock()  # two quick clicks must not start two simulators
        self.cabin = dict(CABIN_DEFAULT, doors=[])
        self._write_cabin()

    def _write_cabin(self) -> None:
        # temp file + rename: the simulator never reads a half-written file
        tmp = SIM_CONTROL.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.cabin))
        os.replace(tmp, SIM_CONTROL)

    def toggle_cabin(self, what: str) -> None:
        """Open/close a door or (un)buckle a belt in the running simulation."""
        c = self.cabin
        if what in ("FL", "FR", "RL", "RR", "Tailgate"):
            opened = what not in c["doors"]
            c["doors"] = [d for d in c["doors"] if d != what] + ([what] if opened else [])
            self.state.event(f"door {what} {'opened' if opened else 'closed'}")
        elif what == "driver_belt":
            c["driver_belt"] = not c["driver_belt"]
            self.state.event(f"driver seat belt {'fastened' if c['driver_belt'] else 'unfastened'}")
        elif what == "passenger":
            c["passenger"] = not c["passenger"]
            self.state.event(f"front passenger {'sits down, not buckled' if c['passenger'] else 'gets out'}")
        elif what == "parked":
            c["parked"], c["crash"] = not c["parked"], False
            self.state.event("driver parks, switches off and walks away (expect walk-away lock)"
                             if c["parked"] else "driver gets back in and drives off")
        elif what == "crash":
            c["crash"], c["parked"] = not c["crash"], False
            self.state.event("airbag unit: FRONTAL CRASH (expect unlock + hazard lights)"
                             if c["crash"] else "crash cleared: new key cycle, driving again")
        self._write_cabin()

    def _env(self) -> dict:
        # Full environment (HOME for the QNX SDK and ssh keys) + the known target.
        return {**os.environ, "QNX_IP": self.ip}

    def _bg(self, args: list[str]) -> subprocess.Popen:
        return subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                env=self._env())

    def _target(self, cmd: str) -> None:
        script = f"source {ROOT}/scripts/env.sh >/dev/null 2>&1 && zgw_ssh {json.dumps(cmd)}"
        threading.Thread(target=subprocess.run, args=(["bash", "-c", script],),
                         kwargs={"capture_output": True, "timeout": 60, "env": self._env()},
                         daemon=True).start()

    def sim_running(self) -> bool:
        return self.sim is not None and self.sim.poll() is None

    def set_sim(self, on: bool, leak: str | None = None) -> None:
        with self.sim_lock:
            self._set_sim(on, leak)

    def _set_sim(self, on: bool, leak: str | None) -> None:
        if on and leak and self.sim_running():  # restart the drive with a slow puncture
            self.sim.terminate()
            try:
                self.sim.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.sim.kill()
                self.sim.wait()
        if on and not self.sim_running():
            extra = ["--leak", leak] if leak else []
            self.sim = self._bg([sys.executable, str(HOST_DIR / "replay" / "zgw_replay.py"),
                                 "--target", self.ip, "sim", "--control", *extra])
            self.state.event(f"vehicle simulator started{f' (slow puncture {leak})' if leak else ''}")
        elif not on and self.sim_running():
            self.sim.terminate()
            self.state.event("vehicle simulator stopped (expect TIMEOUT alerts)")

    def attack(self, name: str) -> None:
        if name.startswith("hmi-"):  # compromised Android head unit, via zgw-hmi-bridge
            self._bg([sys.executable, str(HOST_DIR / "hmi" / "zgw_hmi_client.py"), "--target", self.ip,
                      "attack", name[4:]])
            self.state.event(f"compromised Android HMI: '{name[4:]}' through zgw-hmi-bridge")
            return
        args = [sys.executable, str(HOST_DIR / "attack" / "zgw_attack.py"), "--target", self.ip]
        args += ["spoof-speed", "--smart"] if name == "spoof-speed-smart" else [name]
        self._bg(args + ["--duration", "5"])
        self.state.event(f"attack '{name}' for 5 s")

    def load(self, seconds: int, prio: int) -> None:
        seconds = max(1, min(seconds, 30))  # a demo overload, not a way to lock up the target
        prio = max(1, min(prio, 30))
        self._target(f"nohup /data/zgw/bin/zgw-load -p {prio} -d {seconds} >/dev/null 2>&1 </dev/null &")
        self.state.event(f"CPU overload: all cores busy at FIFO {prio} for {seconds} s")

    def mode(self, naive: bool) -> None:
        self._bg([str(ROOT / "scripts" / "stack.sh"), "start"] + (["-N"] if naive else []))
        self.state.event(f"restarting stack with {'NAIVE' if naive else 'prioritised'} gateway")

    def fault(self, kind: str) -> None:
        if kind == "crash-ids":
            self._target("slay -s SIGSEGV zgw-ids")
            self.state.event("fault: zgw-ids crashed (SIGSEGV)")
        elif kind == "hang-gateway":
            self._target("slay -s SIGSTOP zgw-gateway")
            self.state.event("fault: zgw-gateway hung (SIGSTOP)")

    def reset(self) -> None:
        self._target("/data/zgw/bin/zgw-ctl reset; /data/zgw/bin/zgw-ctl release")
        self.state.event("statistics reset, quarantines released")
        if self.cabin != CABIN_DEFAULT:  # doors shut, belts on, driving again
            self.cabin = dict(CABIN_DEFAULT, doors=[])
            self._write_cabin()
            self.state.event("cabin back to normal: doors closed, driver buckled, driving")


def make_handler(state: State, hu: HeadUnit, actions: Actions):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args) -> None:  # quiet
            pass

        def _json(self, obj, status=HTTPStatus.OK) -> None:
            body = json.dumps(obj).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:
            if self.path == "/events":
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                try:
                    while True:
                        view = state.view()
                        view["hu"] = {"hvac": hu.hvac, "audio": hu.audio}
                        view["sim"] = actions.sim_running()
                        self.wfile.write(f"data: {json.dumps(view)}\n\n".encode())
                        self.wfile.flush()
                        time.sleep(0.1)
                except (BrokenPipeError, ConnectionResetError):
                    return
            path = "index.html" if self.path in ("/", "/index.html") else self.path.lstrip("/")
            file = (STATIC / path).resolve()
            if STATIC not in file.parents or not file.is_file():
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            ctype = {".html": "text/html", ".js": "text/javascript", ".css": "text/css",
                     ".svg": "image/svg+xml"}.get(file.suffix, "application/octet-stream")
            body = file.read_bytes()
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", f"{ctype}; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self) -> None:
            length = int(self.headers.get("Content-Length") or 0)
            try:
                body = json.loads(self.rfile.read(length) or b"{}")
                if not isinstance(body, dict):
                    raise ValueError
            except ValueError:
                return self._json({"error": "bad json"}, HTTPStatus.BAD_REQUEST)
            route = self.path.rstrip("/")
            if route in ("/api/hvac", "/api/audio"):
                return self._json(hu.set(route.rsplit("/", 1)[1], body))
            if route == "/api/sim":
                leak = body.get("leak")
                actions.set_sim(bool(body.get("on")), leak if leak in ("FL", "FR", "RL", "RR") else None)
            elif route == "/api/attack" and body.get("name") in ATTACKS:
                actions.attack(body["name"])
            elif route == "/api/load":
                try:
                    seconds, prio = int(body.get("seconds", 15)), int(body.get("prio", 20))
                except (TypeError, ValueError):
                    return self._json({"error": "bad numbers"}, HTTPStatus.BAD_REQUEST)
                actions.load(seconds, prio)
            elif route == "/api/mode":
                actions.mode(bool(body.get("naive")))
            elif route == "/api/fault" and body.get("kind") in ("crash-ids", "hang-gateway"):
                actions.fault(body["kind"])
            elif route == "/api/cabin" and body.get("toggle") in (
                    "FL", "FR", "RL", "RR", "Tailgate", "driver_belt", "passenger",
                    "parked", "crash"):
                actions.toggle_cabin(body["toggle"])
            elif route == "/api/reset":
                actions.reset()
            else:
                return self._json({"error": "unknown action"}, HTTPStatus.NOT_FOUND)
            return self._json({"ok": True})

    return Handler


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--bind", default="127.0.0.1",
                   help="listen address (default 127.0.0.1: the buttons start attacks, keep them local)")
    p.add_argument("--target", help="QNX target IP (default: auto-detect)")
    p.add_argument("--no-sim", action="store_true", help="don't start the vehicle simulator")
    args = p.parse_args()

    ip = args.target or target_ip()
    db = Database(DBC_PATH)
    state = State(db)
    hu = HeadUnit(db, Sender(ip))
    actions = Actions(state, ip)

    threading.Thread(target=telemetry_listener, args=(state, hu), daemon=True).start()
    # bind first: if the port is taken we stop here, before a simulator is started
    server = ThreadingHTTPServer((args.bind, args.port), make_handler(state, hu, actions))
    server.daemon_threads = True

    def on_term(*_):  # `kill` / pkill: stop the simulator too, never leave an orphan
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, on_term)
    print(f"ZGW dashboard: http://localhost:{args.port}   (QNX target {ip}, telemetry UDP {TELEMETRY_PORT})")
    try:
        if not args.no_sim:
            actions.set_sim(True)
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        actions.set_sim(False)


if __name__ == "__main__":
    main()
