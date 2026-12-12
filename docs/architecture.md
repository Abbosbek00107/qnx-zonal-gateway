# Architecture

## Problem

Vehicles are consolidating dozens of ECUs into a few **zonal controllers** and a
central gateway. One computer now carries brake and steering messages *and*
comfort/infotainment traffic. That is only acceptable if:

1. **Deterministic routing.** A misbehaving low-priority function can never delay
   a safety message beyond its deadline.
2. **Intrusion detection and response.** Forged, replayed or flooding CAN traffic
   is detected in real time and contained without endangering safety functions.
3. **Fault containment.** A crashed or hung service is isolated and restarted;
   nothing else is affected.

This project implements all three on QNX 8.0 and measures them.

## System overview

```
 Host (Linux / WSL2)                         QNX 8.0 target (QEMU x86_64)
 ───────────────────                         ─────────────────────────────────────────────────
 zgw_replay.py  vehicle simulator  ─┐
 zgw_attack.py  attack injector    ─┼─UDP─►  devc-vcan   resource manager
 dashboard      head unit (HVAC,   ─┘        /dev/vcan0 chassis   /dev/vcan1 comfort   /dev/vcan2 rear zone
                audio requests)                 │  ▲                   │  ▲                  ▲
                                                ▼  │                   ▼  │                  │
                                             zgw-gateway  ── safety path  (FIFO 60) ─────────┘
                                                          ── comfort path (FIFO 25) ──► vcan1
                                                          ── comfort-bus firewall
                                                ▲ MsgSend (quarantine)
                                             zgw-ids      passive taps on vcan0 + vcan1 (FIFO 50)
                                             zgw-comfort  HVAC + audio ECUs on vcan1 (FIFO 40)
                                             zgw-telemetry ──UDP JSON──► dashboard (FIFO 22)
                                             zgw-watchdog  spawns + supervises all of the above (FIFO 70)
```

### Buses

| Bus | Path | Role | Traffic |
|---|---|---|---|
| 0 | `/dev/vcan0` | front zone, chassis / safety domain | ESC brake, EPS steering, wheel speeds, engine — from the vehicle simulator or a replayed log |
| 1 | `/dev/vcan1` | comfort / infotainment domain | HVAC and audio ECUs, head unit requests, speed + outside temperature forwarded by the gateway |
| 2 | `/dev/vcan2` | rear zone controller | safety messages forwarded by the gateway (brake lights, rear actuators) |

The message set is defined in [`data/dbc/zgw_demo.dbc`](../data/dbc/zgw_demo.dbc)
(designed for this project, MIT) and the routing/supervision policy in
[`config/routes.conf`](../config/routes.conf).

## Processes

| Process | Role | Priority | Key QNX mechanisms |
|---|---|---|---|
| `devc-vcan` | Virtual CAN driver. One path per bus, broadcast semantics, blocking reads, UDP ingress thread | dispatch thread floats with clients, ingress FIFO 62 | resource manager, custom OCB, deferred `MsgReply`, unblock, `devctl` |
| `zgw-gateway` | Routing core: safety frames forwarded immediately, comfort frames via a queue; comfort-bus firewall; value- and rate-checked request routes from comfort to chassis (drive-mode request); quarantine table | rx-chassis FIFO 60, comfort FIFO 25 | `name_attach`, `MsgReceive/MsgReply`, timer pulses, SCHED_FIFO threads |
| `zgw-ids` | Intrusion detection: unknown id, E2E, rate, flood, timeout, firewall | FIFO 50 | `MsgSend` to gateway (priority inheritance), timer pulses |
| `zgw-comfort` | Simulated ECUs (separate hardware in a real car): HVAC, audio with the media player, and the body controller (BCM: lighting, locks, display dimmer) on the comfort bus, the VCU drive-mode function on the chassis bus | FIFO 40 | timer pulse loop (`MsgReceivePulse`) |
| `zgw-telemetry` | Snapshot to the dashboard every 100 ms | FIFO 22 | `MsgSend` to every service, `devctl` |
| `zgw-cluster` | Instrument cluster on the safety side: trusted speed source (E2E + quarantine check, ESC fallback), freshness, warning lamps, trip computer, persistent odometer ([details](cluster.md)) | FIFO 45 | read-only `/dev/vcan0`, `MsgSend` to gateway + IDS, timer pulses, atomic `rename()` |
| `zgw-hmi-bridge` | Trust boundary for an Android head unit: TCP API, allowlist, rate limit, reports to IDS ([details](hmi-bridge.md)) | FIFO 24 | sockets, `MsgSend` `IDS_REPORT`, timer pulses |
| `zgw-watchdog` | Starts services, heartbeat supervision, crash + hang recovery | FIFO 70 | `posix_spawn`, pulses, `waitpid` thread |
| `zgw-load` | Demo workload: a runaway application busy on every core | FIFO 20 (configurable) | `ThreadCtl(_NTO_TCTL_RUNMASK)` |

Priority ladder (higher pre-empts lower):

```
70  zgw-watchdog          supervision must always run
62  devc-vcan ingress     the "RX interrupt" of the virtual CAN controller
60  gateway safety path   brake / steering forwarding
50  zgw-ids               detection keeps up under load
45  zgw-cluster           driver display: never starved by comfort or infotainment
40  comfort ECUs          simulated external hardware
25  gateway comfort path  comfort forwarding: above apps, below safety
24  zgw-hmi-bridge        Android head-unit commands: trust boundary, below comfort path
22  zgw-telemetry         dashboard stays live during the overload demo
20  zgw-load              runaway infotainment application (demo)
10  everything else       shell, sshd, naive gateway (-N)
```

## Data path of one brake frame

1. `zgw_replay.py` sends a datagram; the **udp-feed** thread of devc-vcan (FIFO 62)
   decodes it and calls `bus_push()`, which timestamps the frame (`CLOCK_MONOTONIC`)
   and stores it in the vcan0 ring.
2. The gateway's **rx-chassis** thread is REPLY-blocked in `read(/dev/vcan0)`. devc-vcan
   answers that pending read with `MsgReply()` — the thread becomes ready at FIFO 60.
3. `route_chassis_frame()` looks the id up in an O(1) table, checks the quarantine list
   and calls `write(/dev/vcan2)`. The devc-vcan thread that receives this write runs at
   the **gateway thread's priority** (QNX client-driven priority).
4. Latency = time after the write − ingress timestamp, accumulated per domain in a
   fixed-size histogram (`zgw/stats.h`).

## Security design

| Threat | Detection | Response |
|---|---|---|
| Compromised head unit sends brake / steering ids | gateway firewall + IDS `FIREWALL` | dropped at the gateway: comfort traffic is never forwarded to chassis or rear |
| Spoofed message without the E2E scheme | IDS `E2E` (checksum) | quarantine if comfort-bound |
| Spoofing with a correct checksum, or replay | IDS `E2E` (alive counter repeats / jumps) and `RATE` (frequency above period) | quarantine if comfort-bound |
| Flooding (DoS) | IDS `FLOOD` (bus load) + top talker | reported |
| Diagnostic probing | IDS `UNKNOWN_ID` | reported; unknown ids are never forwarded |
| ECU silenced (bus-off attack, failure) | IDS `TIMEOUT` | reported; consumers fall back (audio speed compensation → 0) |

**Response policy.** The IDS quarantines attacked ids that the gateway forwards to the
*comfort* domain (e.g. spoofed vehicle speed manipulating speed-dependent volume).
Safety ids are **reported, never silently dropped**: a false positive that removes
brake data from the rear zone would be more dangerous than the attack. The policy is
configurable (`zgw-ids -q comfort|all|none`).

## Fault containment

Every service is a separate process with its own address space; communication is only
by messages. The watchdog sees two failure classes:

* **crash** — the waiter thread's `waitpid()` returns; restart after a 200 ms back-off.
* **hang** — no heartbeat pulse for 500 ms (dead-lock, infinite loop, stopped
  process) — `SIGKILL`, then restart.

If `devc-vcan` restarts, its clients' file descriptors become invalid, they exit with
an error and the watchdog restarts them too: recovery is automatic and ordered.

## Measurement method

* Timestamps are taken inside QNX (`CLOCK_MONOTONIC`), so host and network jitter are
  excluded; the measured interval is ingress-to-forwarded inside the gateway target.
* The target is QEMU (KVM) inside WSL2 — **nested virtualisation**. The hypervisor
  occasionally deschedules a vCPU for milliseconds, which appears as rare outliers
  (~0.05 % of frames above 1 ms even at the highest priority). These outliers are not
  caused by QNX scheduling and would not appear on real hardware.
* Claims are therefore made **comparatively** on the same target: the same workload
  with and without priorities. See [results.md](results.md).
