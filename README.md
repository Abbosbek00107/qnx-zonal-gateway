# QNX Zonal Gateway

**A real-time zonal vehicle gateway with CAN intrusion detection, built on QNX 8.0.**
The brakes stay on time, forged frames get caught, and the infotainment system can't reach the chassis.

Built for the [QNX Global Hackathon](https://qnx.devpost.com), category **Automotive & Mobility**.

**▶ [Demo video (2:48)](https://youtu.be/R93IJlB-UFM)**

[![Demo video: QNX Zonal Gateway](docs/img/cluster-crash.png)](https://youtu.be/R93IJlB-UFM)

## The problem

Car thieves no longer need the key. In documented thefts, criminals pulled a
headlight connector, wired a small device into the CAN bus behind it, and sent
frames that the car trusted, because **CAN has no sender authentication**. Any
node that is wired in can claim to be any ECU.

At the same time, cars are consolidating dozens of ECUs into a few **zonal
computers**. One computer now carries brake and steering messages, comfort
traffic, and an infotainment system running millions of lines of third-party
code. Two things must hold:

1. **A misbehaving low-priority function must never delay a brake message.**
2. **A forged frame must be caught before it does harm**, and the response must
   not endanger the safety functions.

Here is a concrete attack. Every car unlocks its doors after a crash so rescuers
can get in. An attacker who can inject frames forges a "crash" message from the
airbag unit, and the doors open. This project's body controller refuses it, even
when the forged frame carries a valid checksum and a valid counter.

## What it does

| | Result (measured on the QNX target) |
|---|---|
| **Deterministic routing** | Under a runaway load on every CPU core, the safety path had **0 deadline misses** in 3032 brake/steering frames. The same gateway without priorities missed **835** deadlines and **lost 55 %** of the frames. |
| **Intrusion detection and response** | 7 rule types: E2E checksum/counter, rate, flood, timeout, unknown id, firewall, plausibility. Spoofed comfort-bound ids are quarantined. Safety ids are never silently dropped. |
| **Post-crash response** | Doors unlocked, hazard lights on, audio muted **145 µs** after the confirming frame. A forged crash for a parked car is refused and reported. |
| **Fault containment** | A crashed service is restarted in **≈ 0.25 s** and a hung one in **≈ 0.8 s**. Only the faulty service restarts. |
| **Least privilege** | Only the watchdog runs as root. Every other service has its own uid, and **42 system abilities** are denied and locked. The Android bridge cannot even *open* the chassis bus. |
| **Android behind a trust boundary** | An Android Automotive head unit controls climate, audio and drive mode only through a semantic API with an allowlist, range checks and a rate limit. A "hacked" head unit that sends a brake frame is denied and raises an alert. |

Full numbers and how to reproduce them: [docs/results.md](docs/results.md).

## Why QNX

Each requirement maps to a QNX mechanism. None of them is bolted on afterwards.

| Requirement | QNX mechanism used | Where |
|---|---|---|
| Brake frames are never delayed by apps | `SCHED_FIFO` priority ladder (safety 60 > IDS 50 > comfort 25 > apps 20), priority inheritance through message passing and mutexes | `zgw-gateway` |
| A CAN bus that behaves like a real device | **Resource manager** `/dev/vcan0..2`: plain `open/read/write`, readers blocked in the kernel with a deferred `MsgReply()`, so they use no CPU while idle | `devc-vcan` |
| Who may touch which bus | `ConnectClientInfo()` in the resource manager's `open()` handler, with a per-bus uid ACL | `devc-vcan` |
| Services can't lie about who they are | `MsgInfo()` + `ConnectClientInfo()`: the **kernel** reports the sender of every message and pulse. Only the IDS can quarantine, and a heartbeat can't be forged for another process | `zgw-gateway`, `zgw-ids`, `zgw-watchdog` |
| A compromised service can't escalate | `procmgr_ability()` (42 abilities denied and locked), `setuid` to uids 620-626, fail-closed self-checks | every service |
| A hung service can't stall the others | `TimerTimeout()` on every `MsgSend()` (100 ms) | `src/common/ipc.c` |
| Self-healing | `posix_spawn()`, `waitpid()`, heartbeat **pulses** from timers | `zgw-watchdog` |

Every QNX API with the file and function that uses it:
[docs/qnx-evidence.md](docs/qnx-evidence.md).

## Architecture

```mermaid
flowchart LR
  subgraph HOST["Host (Linux / WSL2)"]
    SIM["Vehicle simulator / log replay"]
    ATK["Attack injector"]
    DASH["Dashboard :8080"]
    CLD["Cluster display :8090"]
    AND["Android Automotive HMI app"]
  end
  subgraph QNX["QNX 8.0 target (QEMU x86_64)"]
    VCAN["devc-vcan resource manager<br/>/dev/vcan0 chassis · vcan1 comfort · vcan2 rear"]
    GW["zgw-gateway<br/>safety path FIFO 60 · comfort path FIFO 25 · firewall"]
    IDS["zgw-ids<br/>E2E · rate · flood · timeout · plausibility"]
    COM["zgw-comfort<br/>HVAC · audio · body controller"]
    CL["zgw-cluster<br/>trusted speed · lamps · odometer"]
    BR["zgw-hmi-bridge<br/>trust boundary"]
    TEL["zgw-telemetry"]
    WD["zgw-watchdog (only root)"]
  end
  SIM -- "UDP frames" --> VCAN
  ATK -- "UDP frames" --> VCAN
  DASH -- "head-unit requests" --> VCAN
  VCAN <--> GW
  VCAN <--> COM
  VCAN --> IDS
  VCAN --> CL
  IDS -- "MsgSend: quarantine id" --> GW
  COM -- "MsgSend: implausible crash" --> IDS
  AND -- "TCP 29540, text API" --> BR
  BR -- "allowlisted frames" --> VCAN
  BR -- "violations" --> IDS
  CL -- "UDP 20 Hz" --> CLD
  TEL -- "UDP JSON" --> DASH
  WD -. "spawn · heartbeats · restart" .-> GW
```

Design details: [docs/architecture.md](docs/architecture.md).

## See it

| Dashboard: the head unit, live latency and IDS alerts | Instrument cluster during an attack: speed falls back to a trusted source |
|---|---|
| ![Dashboard](docs/img/dashboard.png) | ![Cluster under attack](docs/img/cluster-attack.png) |

The 3-minute walkthrough is in [docs/demo-script.md](docs/demo-script.md).

## Highlights

* **Virtual CAN driver as a QNX resource manager.** `/dev/vcan0..2` behave like
  real CAN buses (broadcast, no self-echo) through plain `open/read/write`.
  Readers block in the kernel until a frame arrives (deferred `MsgReply`).
* **Priority-separated routing.** The safety path (FIFO 60) forwards brake and
  steering frames to the rear zone, and comfort traffic takes a lower-priority
  path. With a runaway workload on every core, the safety path kept **0 deadline
  misses**. The same gateway without priorities missed **835** and lost 55 % of
  the frames ([results](docs/results.md)).
* **CAN intrusion detection with response.** E2E checksum and alive-counter
  checks, plus rate, flood, timeout, unknown-id and firewall rules. Attacked
  comfort-bound messages are quarantined in the gateway via QNX message passing.
  Safety messages are never silently dropped.
* **Least privilege, enforced by QNX.** Only the watchdog stays root. Every
  service drops to its own uid with `procmgr_ability()` (42 system abilities
  denied and locked, priority capped at 63), verifies the drop, and fails closed.
  The bus driver checks each `open()` against a per-bus policy by caller uid, so
  the Android bridge cannot even read the chassis bus. Control messages are
  accepted only from the right sender, and the kernel identifies that sender
  ([details](docs/architecture.md#least-privilege)).
* **Post-crash response with a plausibility check.** When the airbag unit
  reports a crash, the body controller on QNX does three things within
  **145 µs** of the confirming frame (22 ms including the 2-frame confirmation):
  it unlocks every door, switches the hazard lights on, and mutes the audio for
  the emergency call. A forged "crash" that passes the E2E check (valid
  checksum, consecutive counters) is still refused if the car is parked and
  switched off and the chassis bus never saw it. The doors stay locked and the
  IDS raises `PLAUSIBILITY` ([details](docs/architecture.md#post-crash-response)).
  The BCM also locks the car when the driver walks away.
* **Self-healing.** A watchdog starts every service, receives heartbeat pulses,
  and automatically restarts crashed (≈ 0.25 s) or hung (≈ 0.8 s) services.
* **Comfort domain.** Simulated HVAC and audio ECUs run on the comfort bus,
  driven from the dashboard acting as the head unit: temperature, fan, A/C, air
  mode, volume, source, EQ, and speed-compensated volume.
* **Instrument cluster on QNX.** `zgw-cluster` decides what the driver may see:
  * speed only from an E2E-verified, non-quarantined source, falling back to
    the ESC wheel speeds under attack;
  * stale data shown as `--`;
  * warning lamps (tyre pressure, security, brake, ABS);
  * a Euro NCAP-style seat-belt reminder;
  * a door-ajar warning from the zone controller;
  * the hybrid state (EV / Hybrid / Charging);
  * a trip computer and a crash-safe odometer.

  The browser cluster ([`host/cluster/`](host/cluster/)) only draws it, and it
  keeps running when Android is gone ([docs](docs/cluster.md)).
* **Android head unit behind a QNX trust boundary.** An Android Automotive app
  ([`android/`](android/)) controls climate and audio only through
  `zgw-hmi-bridge`. The bridge exposes a semantic API with an allowlist, range
  checks and a rate limit, and reports to the IDS. The app is a full launcher
  (home, drive, climate, media, security).
  * A drive-mode request crosses from comfort to chassis only through a checked
    gateway request route. The VCU has the last word, and the result appears on
    the QNX cluster.
  * A "hacked" head unit that sends a brake frame is denied and raises an alert.
    With the allowlist off, the gateway firewall still drops it.

## Components

| Component | Path | What it does |
|---|---|---|
| `devc-vcan` | [`src/devc-vcan/`](src/devc-vcan/) | Virtual CAN resource manager: multi-bus rings, blocking reads, unblock, `devctl` stats, per-uid ACL, UDP ingress thread |
| `zgw-gateway` | [`src/zgw-gateway/`](src/zgw-gateway/) | Routing core: priority-separated safety/comfort paths, firewall, quarantine, control API |
| `zgw-ids` | [`src/zgw-ids/`](src/zgw-ids/) | Intrusion detection and response policy |
| `zgw-watchdog` | [`src/zgw-watchdog/`](src/zgw-watchdog/) | Service launcher and supervisor (crash + hang recovery) |
| `zgw-comfort` | [`src/zgw-comfort/`](src/zgw-comfort/) | HVAC, audio/media player and body controller with post-crash response (timer-pulse driven) |
| `zgw-telemetry` | [`src/zgw-telemetry/`](src/zgw-telemetry/) | Low-priority state publisher for the dashboard |
| `zgw-cluster` | [`src/zgw-cluster/`](src/zgw-cluster/) | Instrument-cluster service: trusted speed source, freshness, warning lamps, trip computer, persistent odometer ([docs](docs/cluster.md)) |
| `zgw-hmi-bridge` | [`src/zgw-hmi-bridge/`](src/zgw-hmi-bridge/) | Trust boundary for an Android head unit: semantic TCP API, allowlist, rate limit, IDS reporting ([docs](docs/hmi-bridge.md)) |
| `zgw-ctl` | [`src/zgw-ctl/`](src/zgw-ctl/) | CLI: `stats`, `alerts`, `services`, `quarantine`, … |
| `zgw-candump` / `zgw-cansend` | [`src/zgw-candump/`](src/zgw-candump/), [`src/zgw-cansend/`](src/zgw-cansend/) | Bus tools for the QNX shell |
| `zgw-load` / `zgw-info` | [`src/zgw-load/`](src/zgw-load/), [`src/zgw-info/`](src/zgw-info/) | Overload generator; target info + timer-jitter baseline |
| Android HMI | [`android/`](android/) | Android Automotive head-unit app (Kotlin): climate, audio, drive mode, live trust-boundary view |
| Host tools | [`host/`](host/) | Dashboard, vehicle simulator / log replay, attack injector (Python stdlib) |
| Vehicle network | [`data/dbc/zgw_demo.dbc`](data/dbc/zgw_demo.dbc), [`config/`](config/) | Open demo DBC, routing table, service table, bus ACL |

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

Attack it from the host:

```bash
python3 host/attack/zgw_attack.py spoof-speed --smart   # valid checksum, own counter
python3 host/attack/zgw_attack.py hu-brake              # head unit sends a brake frame
python3 host/attack/zgw_attack.py fake-crash            # forged crash to unlock a parked car
```

`scripts/privcheck.sh` (from the host) shows who runs as which uid, the bus policy,
and a brake frame sent with the HMI bridge's identity being refused.
`scripts/demo-check.sh --reset` checks that everything is up and clean before a
demo (services and their uids, host servers, one simulator, free memory).

Reproduce the measurements: `scripts/bench.sh` (latency, prioritised vs naive) and
the attack scenarios in [docs/results.md](docs/results.md). Full environment setup:
[docs/dev-environment.md](docs/dev-environment.md).

## Limitations and next steps

* **Simulated buses.** The CAN buses are virtual, and the target is QEMU. The
  services only use `open/read/write` on `/dev/vcanN`, so moving to real hardware
  means replacing `devc-vcan` with a CAN controller driver that serves the same
  paths. Gateway, IDS and body controller don't change.
* **Host jitter.** Latency was measured in QEMU under WSL2. On a loaded Windows
  host, a few frames per minute can miss the 1 ms deadline because the whole VM
  is descheduled. On dedicated hardware this source of jitter disappears.
* **Next:** run on a Raspberry Pi 4 or an automotive board with a real CAN
  controller; add SecOC-style message authentication on top of the E2E checks;
  persist IDS evidence for forensics.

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
recordings stay in `data/private/` (git-ignored). See [data/README.md](data/README.md).

## License

[MIT](LICENSE)
