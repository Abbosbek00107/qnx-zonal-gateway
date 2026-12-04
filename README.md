# QNX Zonal Gateway

**A real-time zonal vehicle gateway with CAN intrusion detection, built on QNX 8.0.**

> Status: 🚧 work in progress for the [QNX Global Hackathon](https://qnx.devpost.com) — category **Automotive & Mobility**.

Modern vehicles are moving from dozens of isolated ECUs to a few *zonal* computers
that route traffic between safety-critical domains (brakes, steering) and
non-critical ones (infotainment, comfort). That consolidation is only safe if
the gateway can **guarantee** that a misbehaving low-priority function never
delays a brake message — and if it can spot a forged CAN frame before it reaches
an actuator. This project demonstrates both on QNX 8.0.

## Architecture

```
 Host (Linux/WSL)                         QNX 8.0 target (QEMU or Raspberry Pi 5)
 ────────────────                         ───────────────────────────────────────
 CAN log replay  ──UDP──►  /dev/vcan0   virtual CAN driver (resource manager)
 attack injector                │
                                ▼   QNX message passing
                          zgw-gateway   DBC-based routing, priority per domain
                           ├─► safety domain       (SCHED_FIFO, high priority)
                           └─► comfort / infotainment (low priority)
                          zgw-ids       timing / spoofing / flood detection
                          zgw-watchdog  pulse heartbeats, restarts failed services
                                │
                                ▼
                          dashboard     live signals, latency, IDS alerts
```

See [docs/architecture.md](docs/architecture.md) for details.

## Components

| Component | Path | Status |
|---|---|---|
| `zgw-info` — target inspection and timer-jitter baseline | `src/zgw-info/` | ✅ |
| `devc-vcan` — virtual CAN resource manager (multi-bus, blocking reads, UDP feed) | `src/devc-vcan/` | ✅ |
| `zgw-candump` / `zgw-cansend` — bus tools for QNX | `src/zgw-candump/`, `src/zgw-cansend/` | ✅ |
| `zgw-gateway` — real-time routing core | `src/zgw-gateway/` | planned |
| `zgw-ids` — CAN intrusion detection | `src/zgw-ids/` | planned |
| `zgw-watchdog` — heartbeat supervision and recovery | `src/zgw-watchdog/` | planned |
| Host replay / attack tools | `host/` | planned |
| Dashboard | `host/dashboard/` | planned |

## Build and run

| | |
|---|---|
| **QNX version** | QNX SDP 8.0 (QNX Everywhere, non-commercial licence) |
| **Target** | QEMU x86_64 image built with `mkqnximage` (Raspberry Pi 5 via `ARCH=aarch64le`) |
| **Toolchain** | `qcc` (GCC 12.2.0), variant `gcc_ntox86_64` |
| **Host** | Ubuntu 24.04 (native or WSL2) |

```bash
source ~/qnx800/qnxsdp-env.sh      # QNX SDP 8.0 environment
scripts/vm.sh rebuild               # first time: create + boot the QNX QEMU image
make                                # cross-compile everything for QNX
scripts/run.sh zgw-info -n 2000 -p 50   # deploy and run on the target
```

Full environment setup: [docs/dev-environment.md](docs/dev-environment.md).

## How this project uses QNX

Every QNX-specific API and where it is used is listed in
[docs/qnx-evidence.md](docs/qnx-evidence.md).

## License

[MIT](LICENSE)
