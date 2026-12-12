"""Locate the QNX target and project files from the host tools."""
from __future__ import annotations

import json
import os
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DBC_PATH = ROOT / "data" / "dbc" / "zgw_demo.dbc"
# Cabin state the dashboard asks the running simulator for (doors, belts).
SIM_CONTROL = Path(os.environ.get("TMPDIR", "/tmp")) / "zgw-sim-control.json"
ROUTES_PATH = ROOT / "config" / "routes.conf"
LEASES = Path("/var/lib/libvirt/dnsmasq/virbr0.status")


def target_ip() -> str:
    """$QNX_IP, else the newest DHCP lease of the libvirt bridge (same as scripts/env.sh)."""
    if ip := os.environ.get("QNX_IP"):
        return ip
    try:
        leases = json.loads(LEASES.read_text() or "[]")
        if leases:
            return max(leases, key=lambda e: e.get("expiry-time", 0))["ip-address"]
    except (OSError, ValueError, KeyError):
        pass
    try:  # fall back to the shell helper
        out = subprocess.run(
            ["bash", "-c", f"source {ROOT}/scripts/env.sh >/dev/null && zgw_target_ip"],
            capture_output=True, text=True, timeout=10,
        )
        if out.returncode == 0 and out.stdout.strip():
            return out.stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        pass
    raise SystemExit("cannot find the QNX target - is the VM running? (or set QNX_IP)")


def load_routes() -> dict[int, dict]:
    """Parse config/routes.conf -> {id: {src, dst, domain, period_ms, e2e, name}}."""
    routes = {}
    for line in ROUTES_PATH.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        cid, src, dst, domain, period, e2e, name = line.split()[:7]
        routes[int(cid, 16)] = {
            "src": int(src),
            "dst": None if dst == "-" else int(dst),
            "domain": domain,
            "period_ms": int(period),
            "e2e": e2e == "1",
            "name": name,
        }
    return routes
