#!/usr/bin/env python3
"""Expose zgw-hmi-bridge (QNX VM, libvirt network) on the development host.

The Android emulator reaches the Windows/Linux host as 10.0.2.2, but the QNX
VM sits on a private libvirt network inside WSL2.  This forwards
  0.0.0.0:29540 (WSL2 / host)  ->  <QNX target>:29540
and WSL2 publishes the port on Windows' localhost, so the emulator can connect
to 10.0.2.2:29540.  It is a plain byte pipe - all checks stay on QNX.

  python3 host/hmi/bridge_forward.py            # target auto-detected
"""
from __future__ import annotations

import argparse
import socket
import sys
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from zgw.target import target_ip  # noqa: E402


def pipe(src: socket.socket, dst: socket.socket) -> None:
    try:
        while data := src.recv(65536):
            dst.sendall(data)
    except OSError:
        pass
    finally:
        for s in (src, dst):
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--target", help="QNX target IP (default: auto / $QNX_IP)")
    ap.add_argument("--port", type=int, default=29540)
    ap.add_argument("--listen", default="0.0.0.0")
    args = ap.parse_args()
    target = args.target or target_ip()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.listen, args.port))
    srv.listen(8)
    print(f"forwarding {args.listen}:{args.port} -> {target}:{args.port}", flush=True)
    while True:
        client, addr = srv.accept()
        try:
            upstream = socket.create_connection((target, args.port), timeout=3)
            upstream.settimeout(None)
        except OSError as exc:
            print(f"{addr[0]}: cannot reach QNX bridge: {exc}", flush=True)
            client.close()
            continue
        print(f"{addr[0]}:{addr[1]} connected", flush=True)
        for a, b in ((client, upstream), (upstream, client)):
            threading.Thread(target=pipe, args=(a, b), daemon=True).start()


if __name__ == "__main__":
    raise SystemExit(main())
