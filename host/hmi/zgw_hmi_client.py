#!/usr/bin/env python3
"""Reference client for zgw-hmi-bridge - the same protocol the Android app speaks.

Examples:
  python3 host/hmi/zgw_hmi_client.py watch                 # print STATE lines
  python3 host/hmi/zgw_hmi_client.py send "HVAC temp=21.5 fan=4"
  python3 host/hmi/zgw_hmi_client.py send "AUDIO vol=18"
  python3 host/hmi/zgw_hmi_client.py attack raw-brake      # compromised head unit
  python3 host/hmi/zgw_hmi_client.py attack flood
  python3 host/hmi/zgw_hmi_client.py attack fuzz
  python3 host/hmi/zgw_hmi_client.py shell                 # type commands by hand
"""
from __future__ import annotations

import argparse
import json
import socket
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from zgw.target import target_ip  # noqa: E402

PORT = 29540


class Bridge:
    """Line-oriented connection; STATE lines are kept apart from replies."""

    def __init__(self, host: str, port: int = PORT, name: str = "py-hmi", timeout: float = 3.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""
        self.state: dict | None = None
        hello = self.command(f"HELLO {name}")
        if not hello.startswith("OK HELLO"):
            raise RuntimeError(f"unexpected greeting: {hello}")
        self.hello = hello

    def _line(self) -> str:
        while b"\n" not in self.buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("bridge closed the connection")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode(errors="replace")

    def read(self) -> str:
        """Next non-STATE line; STATE lines update self.state."""
        while True:
            line = self._line()
            if line.startswith("STATE "):
                self.state = json.loads(line[6:])
                continue
            return line

    def next_state(self) -> dict:
        while True:
            line = self._line()
            if line.startswith("STATE "):
                self.state = json.loads(line[6:])
                return self.state

    def command(self, text: str) -> str:
        self.sock.sendall(text.encode() + b"\n")
        return self.read()

    def close(self) -> None:
        self.sock.close()


def fmt_state(s: dict) -> str:
    sp = "--" if s.get("speed") is None else f"{s['speed']:5.1f}"
    h, a, gw, b = s.get("hvac") or {}, s.get("audio") or {}, s.get("gw") or {}, s["bridge"]
    return (f"speed {sp} km/h | cabin {h.get('cabin', '--')} -> {h.get('target', '--')} C "
            f"fan {h.get('fan', '-')} | vol {a.get('vol', '-')} (eff {a.get('eff', '-')}) | "
            f"safety avg {gw.get('safety_avg_us', '-')} us miss {gw.get('miss', '-')} | "
            f"bridge ok {b['accepted']} deny {b['denied']} rate {b['rate_limited']}")


def attack(br: Bridge, kind: str) -> int:
    """Behave like a compromised head-unit app.  Every step must be refused."""
    ok = True
    if kind == "raw-brake":
        for frame in ("100#FF00000000000000", "110#7F7F000000000000", "120#00"):
            r = br.command(f"RAW {frame}")
            print(f"RAW {frame:22s} -> {r}")
            ok &= r.startswith("DENY")
        r = br.command("RAW 310#2C13")  # a legitimate HVAC request still works
        print(f"RAW 310#2C13 (allowed)  -> {r}")
        ok &= r.startswith("OK")
    elif kind == "flood":
        replies = []
        for i in range(60):
            replies.append(br.command(f"AUDIO vol={i % 40}"))
        denied = sum(r.startswith("DENY RATE") for r in replies)
        print(f"60 commands back-to-back: {60 - denied} accepted, {denied} rate-limited")
        ok &= denied > 0
    elif kind == "fuzz":
        cases = ["HVAC temp=99", "HVAC fan=-1", "AUDIO vol=1000", "HVAC temp=21;rm",
                 "RAW 7FF#", "RAW 12345678#00", "XYZZY", "AUDIO bass=11"]
        for c in cases:
            time.sleep(0.12)  # stay under the rate limit: test validation only
            r = br.command(c)
            print(f"{c:22s} -> {r}")
            ok &= r.startswith(("ERR", "DENY"))
    else:
        raise SystemExit(f"unknown attack {kind}")
    print("RESULT:", "all malicious commands refused" if ok else "UNEXPECTED ACCEPT")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--target", help="QNX target IP (default: auto / $QNX_IP)")
    ap.add_argument("--port", type=int, default=PORT)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("watch")
    s = sub.add_parser("send")
    s.add_argument("line", nargs="+")
    a = sub.add_parser("attack")
    a.add_argument("kind", choices=["raw-brake", "flood", "fuzz"])
    sub.add_parser("shell")
    args = ap.parse_args()

    br = Bridge(args.target or target_ip(), args.port)
    print(br.hello)
    try:
        if args.cmd == "watch":
            while True:
                print(fmt_state(br.next_state()), flush=True)
        elif args.cmd == "send":
            for line in args.line:
                print(br.command(line))
        elif args.cmd == "attack":
            return attack(br, args.kind)
        elif args.cmd == "shell":
            stop = False

            def reader() -> None:
                while not stop:
                    try:
                        line = br._line()
                    except (ConnectionError, OSError):
                        return
                    if not line.startswith("STATE "):
                        print("<", line)

            br.sock.settimeout(None)
            threading.Thread(target=reader, daemon=True).start()
            for line in sys.stdin:
                br.sock.sendall(line.encode())
            stop = True
    except (KeyboardInterrupt, BrokenPipeError):
        pass
    finally:
        br.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
