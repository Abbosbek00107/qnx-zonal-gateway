# Host tools

Python 3.10+ tools that run on the development host (Linux / WSL2) and talk to
the QNX target over the libvirt network. **Standard library only** — no `pip install`.

| Tool | Purpose |
|---|---|
| [`dashboard/server.py`](dashboard/server.py) | Live dashboard on <http://localhost:8080>: vehicle signals, gateway latency, IDS alerts, services; HVAC + audio controls (acts as the head unit); demo scenario buttons. Starts the simulator by default. |
| [`replay/zgw_replay.py`](replay/zgw_replay.py) | `sim`: drive-cycle vehicle simulator for the chassis bus (E2E-protected). `sim --leak RR`: same drive with a slow puncture (cluster TPMS warning). `sim --control`: also follow the dashboard's Cabin buttons (doors, belts, park, crash). `log FILE`: replay a `candump -l` log with original timing. |
| [`attack/zgw_attack.py`](attack/zgw_attack.py) | Attack scenarios for the IDS: `spoof-speed [--smart]`, `replay`, `flood`, `unknown`, `hu-brake`, `fake-crash` (forged crash that beats E2E; refused by the BCM's plausibility check). |
| [`hmi/zgw_hmi_client.py`](hmi/zgw_hmi_client.py) | Reference client for `zgw-hmi-bridge` (the protocol the Android app speaks): `watch`, `send`, `attack raw-brake|flood|fuzz`, `shell`. |
| [`cluster/server.py`](cluster/server.py) | Instrument cluster on <http://localhost:8090>: renders the frames `zgw-cluster` streams from QNX (UDP 29538). No vehicle logic; shows "no signal" when QNX is silent. |
| [`hmi/bridge_forward.py`](hmi/bridge_forward.py) | Publishes the QNX bridge port (29540) on the host so the Android emulator can reach it as `10.0.2.2` — see [`android/README.md`](../android/README.md). |
| [`zgw/`](zgw/) | Shared library: DBC codec (Intel + Motorola), E2E, UDP wire format, target discovery. |
| [`tests/`](tests/) | `python3 host/tests/test_dbc.py` (or `pytest host/tests`). |

The target IP is detected from the libvirt DHCP leases; override with
`QNX_IP=… ` or `--target`

## Your own CAN logs

`zgw_replay.py log` accepts `candump -l` files. Keep real recordings in
`data/private/` (git-ignored) and never commit OEM databases or firmware —
see [`data/README.md`](../data/README.md). Map interfaces to buses with
`--map can0=0,can1=1`.
