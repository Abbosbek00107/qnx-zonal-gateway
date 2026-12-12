# QNX Zonal Gateway

**A real-time zonal vehicle gateway with CAN intrusion detection, built on QNX 8.0.**

Built for the [QNX Global Hackathon](https://qnx.devpost.com) — category **Automotive & Mobility**.

Modern vehicles are moving from dozens of isolated ECUs to a few *zonal*
computers that route traffic between safety-critical domains (brakes, steering)
and non-critical ones (comfort, infotainment). That consolidation is only safe if
the gateway can **guarantee** that a misbehaving low-priority function never
delays a brake message — and if it can spot a forged CAN frame before it does
harm. This project builds such a gateway on QNX 8.0 and **measures** both.

![Dashboard](docs/img/dashboard.png)

## Highlights

* **Virtual CAN driver as a QNX resource manager** — `/dev/vcan0..2` behave like
  real CAN buses (broadcast, no self-echo) through plain `open/read/write`;
  readers block in the kernel until a frame arrives (deferred `MsgReply`).
* **Priority-separated routing** — the safety path (FIFO 60) forwards brake and
  steering frames to the rear zone; comfort traffic takes a lower-priority path.
  Under a runaway workload on every core, the safety path kept **0 deadline
  misses**; the same gateway without priorities missed **835** and lost 55 % of
  the frames ([results](docs/results.md)).
* **CAN intrusion detection with response** — E2E checksum / alive-counter
  checks, rate, flood, timeout, unknown-id and firewall rules; attacked
  comfort-bound messages are quarantined in the gateway via QNX message passing,
  safety messages are never silently dropped.
* **Least privilege, enforced by QNX** — only the watchdog stays root. Every
  service drops to its own uid with `procmgr_ability()` (42 system abilities
  denied and locked, priority capped at 63) and verifies it, failing closed. The
  bus driver checks each `open()` against a per-bus policy by caller uid: the
  Android bridge cannot even read the chassis bus
  ([details](docs/architecture.md#least-privilege)).
* **Post-crash response with a plausibility check** — when the airbag unit
  reports a crash, the body controller on QNX unlocks every door, switches the
  hazard lights on and mutes the audio for the emergency call: **145 µs** after
  the confirming frame (22 ms including the 2-frame confirmation). A forged
  "crash" that passes the E2E check (valid checksum, consecutive counters) is
  still refused for a parked car — the doors stay locked and the IDS raises
  `PLAUSIBILITY` ([details](docs/architecture.md#post-crash-response)). The
  BCM also locks the car when the driver walks away.
* **Self-healing** — a watchdog starts every service, receives heartbeat pulses
  and restarts crashed (≈ 0.25 s) or hung (≈ 0.8 s) services automatically.
* **Comfort domain** — simulated HVAC and audio ECUs on the comfort bus, driven
  from the dashboard acting as the head unit (temperature, fan, A/C, air mode,
  volume, source, EQ, speed-compensated volume).
* **Instrument cluster on QNX** — `zgw-cluster` decides what the driver may
  see: speed only from an E2E-verified, non-quarantined source (falls back to the
  ESC wheel speeds under attack), stale data shown as `--`, warning lamps (tyre
  pressure, security, brake, ABS), a Euro NCAP-style seat-belt reminder, a
  door-ajar warning from the zone controller, the hybrid state (EV / Hybrid /
  Charging), trip computer and a crash-safe odometer. The
  browser cluster ([`host/cluster/`](host/cluster/)) only draws it — it keeps
  running when Android is gone ([docs](docs/cluster.md)).
* **Android head unit behind a QNX trust boundary** — an Android Automotive app
  ([`android/`](android/)) controls climate and audio only through
  `zgw-hmi-bridge`. The bridge exposes a semantic API, an allowlist, range checks
  and a rate limit, and reports to the IDS. The app is a full launcher (home,
  drive, climate, media, security). A drive-mode request crosses from comfort to
  chassis only through a checked gateway request route, the VCU has the last word,
  and the result appears on the QNX cluster. A "hacked" head unit that sends a brake frame is denied
  and raises an alert; with the allowlist off, the gateway firewall still drops it.

## Architecture

```
 Host (Linux/WSL2)                        QNX 8.0 target (QEMU x86_64, 2 CPUs)
 ─────────────────                        ──────────────────────────────────────────────────
 vehicle simulator / log replay ─┐
 attack injector                 ├─UDP─►  devc-vcan   /dev/vcan0 chassis · vcan1 comfort · vcan2 rear
 dashboard = head unit (HVAC,    ┘                │
 audio requests)                                  ▼  read() / write()
       ▲                                  zgw-gateway   safety path FIFO 60 ──► vcan2 (rear zone)
       │                                                comfort path FIFO 25 ─► vcan1
       │                                                firewall on the comfort bus
       │                                        ▲ MsgSend: quarantine id
       │                                  zgw-ids       E2E · rate · flood · timeout · firewall
       │                                  zgw-comfort   HVAC + audio ECUs on vcan1
       └──────────UDP JSON────────────────zgw-telemetry
                                          zgw-watchdog  posix_spawn + heartbeat pulses → restart
 cluster (browser :8090) ◄──UDP 20 Hz──── zgw-cluster   FIFO 45, reads vcan0 · E2E · lamps · odometer
 Android emulator (AAOS)
 ZGW HMI app ───TCP 29540, text API──────► zgw-hmi-bridge allowlist · range · rate limit → vcan1
                                                        violations → zgw-ids (HMI alert)
```

Details: [docs/architecture.md](docs/architecture.md) · QNX APIs and where they are
used: [docs/qnx-evidence.md](docs/qnx-evidence.md) · measurements:
[docs/results.md](docs/results.md).

## Components

| Component | Path | What it does |
|---|---|---|
| `devc-vcan` | [`src/devc-vcan/`](src/devc-vcan/) | Virtual CAN resource manager: multi-bus rings, blocking reads, unblock, `devctl` stats, UDP ingress thread |
| `zgw-gateway` | [`src/zgw-gateway/`](src/zgw-gateway/) | Routing core: priority-separated safety/comfort paths, firewall, quarantine, control API |
| `zgw-ids` | [`src/zgw-ids/`](src/zgw-ids/) | Intrusion detection and response policy |
| `zgw-watchdog` | [`src/zgw-watchdog/`](src/zgw-watchdog/) | Service launcher and supervisor (crash + hang recovery) |
| `zgw-comfort` | [`src/zgw-comfort/`](src/zgw-comfort/) | HVAC, audio/media player and body controller simulation (timer-pulse driven) |
| `zgw-telemetry` | [`src/zgw-telemetry/`](src/zgw-telemetry/) | Low-priority state publisher for the dashboard |
| `zgw-cluster` | [`src/zgw-cluster/`](src/zgw-cluster/) | Instrument-cluster service: trusted speed source, freshness, warning lamps, trip computer, persistent odometer ([docs](docs/cluster.md)) |
| `zgw-hmi-bridge` | [`src/zgw-hmi-bridge/`](src/zgw-hmi-bridge/) | Trust boundary for an Android head unit: semantic TCP API, allowlist, rate limit, IDS reporting ([docs](docs/hmi-bridge.md)) |
| `zgw-ctl` | [`src/zgw-ctl/`](src/zgw-ctl/) | CLI: `stats`, `alerts`, `services`, `quarantine`, … |
| `zgw-candump` / `zgw-cansend` | [`src/zgw-candump/`](src/zgw-candump/), [`src/zgw-cansend/`](src/zgw-cansend/) | Bus tools for the QNX shell |
| `zgw-load` / `zgw-info` | [`src/zgw-load/`](src/zgw-load/), [`src/zgw-info/`](src/zgw-info/) | Overload generator; target info + timer-jitter baseline |
| Android HMI | [`android/`](android/) | Android Automotive head-unit app (Kotlin): climate, audio, live trust-boundary view |
| Host tools | [`host/`](host/) | Dashboard, vehicle simulator / log replay, attack injector (Python stdlib) |
| Vehicle network | [`data/dbc/zgw_demo.dbc`](data/dbc/zgw_demo.dbc), [`config/`](config/) | Open demo DBC, routing table, service table |

## Build and run

| | |
|---|---|
| **QNX version** | QNX SDP 8.0 (QNX Everywhere, non-commercial licence) |
| **Target** | QEMU x86_64 image built with `mkqnximage` (ARM64 builds: `make ARCH=aarch64le`) |
| **Toolchain** | `qcc` (GCC 12.2.0), variant `gcc_ntox86_64` |
| **Host** | Ubuntu 24.04 (native or WSL2), Python 3.10+ |

```bash
source ~/qnx800/qnxsdp-env.sh          # QNX SDP 8.0 environment
scripts/vm.sh rebuild                   # first time: create + boot the QNX QEMU image
make                                    # cross-compile all components for QNX
scripts/deploy.sh                       # copy binaries + config to /data/zgw on the target
scripts/stack.sh start                  # watchdog starts and supervises every service
python3 host/dashboard/server.py        # dashboard + vehicle simulator -> http://localhost:8080
python3 host/cluster/server.py          # instrument cluster -> http://localhost:8090
```

Try it from the QNX shell (`scripts/vm.sh ssh`):

```sh
cd /data/zgw/bin
./zgw-ctl stats            # latency per domain, drops, quarantines
./zgw-ctl alerts           # IDS alerts
./zgw-ctl services         # watchdog view
./zgw-candump 2            # rear-zone bus: brake/steering frames forwarded by the gateway
slay -s SIGSTOP zgw-gateway   # hang the gateway - the watchdog restarts it
```

`scripts/privcheck.sh` (from the host) shows who runs as which uid, the bus policy,
and a brake frame sent with the HMI bridge's identity being refused.
`scripts/demo-check.sh --reset` checks that everything is up and clean before a
demo (services and their uids, host servers, one simulator, free memory); the
3-minute walkthrough is in [docs/demo-script.md](docs/demo-script.md).

Reproduce the measurements: `scripts/bench.sh` (latency, prioritised vs naive) and
the attack scenarios in [docs/results.md](docs/results.md). Full environment setup:
[docs/dev-environment.md](docs/dev-environment.md).

## Codelab

[Build a Virtual CAN Bus Driver on QNX 8.0](codelab/qnx-can-resource-manager.md) is a
step-by-step tutorial for a teaching-sized version of `devc-vcan`:
[`codelab/minican/minican.c`](codelab/minican/minican.c), about 300 lines. It covers path
space, per-open OCBs, blocking reads with deferred replies, unblock handling,
caller-uid access control and dropping root. It is written in the
[QNX codelabs](https://github.com/qnx/codelabs) format, and every output in it was
captured on a QNX 8.0 target.

## Data and licensing

The demo vehicle network (DBC, simulator) was designed from scratch for this
project. No OEM databases, firmware or proprietary logs are included; real
recordings stay in `data/private/` (git-ignored) — see [data/README.md](data/README.md).

## License

[MIT](LICENSE)
