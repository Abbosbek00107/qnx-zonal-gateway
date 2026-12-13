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
| Forged crash signal to open a parked car | receiver-side plausibility in the BCM → IDS `PLAUSIBILITY` | refused, doors stay locked |

**Response policy.** The IDS quarantines attacked ids that the gateway forwards to the
*comfort* domain (e.g. spoofed vehicle speed manipulating speed-dependent volume).
Safety ids are **reported, never silently dropped**: a false positive that removes
brake data from the rear zone would be more dangerous than the attack. The policy is
configurable (`zgw-ids -q comfort|all|none`).

## Post-crash response

A real car unlocks its doors and switches the hazard lights on after a crash, so
rescuers can get in. The same function is also a target: a thief who can send a
"crash" frame wants exactly that unlock.

```
SRS (airbag unit)                zgw-gateway                 zgw-comfort (BCM)
SRS_Crash 0x050, 20 ms,  --vcan0--> safety path (FIFO 60) --vcan1--> E2E: checksum + alive counter
E2E protected                                                         confirm: 2 consecutive frames
                                                                      plausible: car in use (READY on,
                                                                        or > 5 km/h in the last 2 s)
                                                                      -> unlock, hazard, mute audio
                                                                         BCM_Status 0x350 sent at once
```

* The decision is made by the receiver, on the copy the gateway forwarded. The
  BCM also reads the chassis copy as a timestamp for the response time, and as
  proof of origin: a crash frame that never appeared on the chassis bus (written
  straight onto the comfort bus) is ignored. READY and the speed used for the
  plausibility check are taken from the chassis bus only (E2E-valid speed).
* **E2E alone is not enough.** The `fake-crash` attack sends valid checksums in
  bursts of consecutive alive counters, so inside a burst the counter check
  passes. The plausibility rule refuses it anyway: a parked car - READY off and
  standing still - is not in use and cannot report a crash. A car in use can,
  even at standstill (hit from behind at a red light), so READY on is enough.
  The BCM reports the refusal to
  the IDS (`ZGW_MSG_IDS_REPORT`, type `PLAUSIBILITY`).
* The state is latched until the next key cycle (READY off → on).
* Response time is measured from the first crash frame on the chassis bus to the
  BCM's unlock frame, and shown on the cluster.
* **Residual risk:** an attacker who forges a crash while the car is moving
  makes the doors unlock and the hazard lights come on. That is the safe
  direction (no brake or steering effect), and the IDS still reports the
  counter and rate anomalies.

Measured on the QEMU target:

| Scenario | Result |
|---|---|
| Crash while driving | doors unlocked, hazard on, audio muted: **145 µs** after the confirming frame, 22 ms after the first (2 × 20 ms confirmation) |
| `fake-crash` attack, car parked (600 frames in 3 s) | 100 refused as implausible, 89 refused as out of sequence; doors stayed locked; IDS: `PLAUSIBILITY` 2, `E2E` 474, `RATE` 14 |
| Park and walk away | READY off, P, every door closed for 3 s → `walk-away lock - doors locked`; READY on unlocks |

## Least privilege

The watchdog (the supervisor) is the only ZGW process that stays root. Every service
does its privileged start-up work as root, then calls `zgw_drop_root()`
(`src/common/privilege.c`) before it handles a single frame:

1. **`procmgr_ability()`**: keep only SCHED_FIFO priorities **1..63** (subrange),
   high-resolution timers and pulses to other users' processes (the heartbeat).
   Deny **42** system-level abilities (path space, physical memory, I/O ports,
   interrupts, spawn/fork, setuid, reboot, clock, tracing, other processes'
   memory and abilities, mounting, security policy) in *both* the root and the
   non-root domain, and **lock** them.
2. **`setgroups()` / `setgid()` / `setuid()`** to the service's own uid (620-626, see
   `zgw/privilege.h`). Real, effective and saved ids change, so there is no way back.
3. **Verify, fail closed.** `setuid(0)`, claiming path space and I/O privilege must all
   be refused. If anything succeeds, the service exits instead of running with more
   rights than planned.

**Which bus a service may use** is decided by the bus driver itself. The nodes are
mode `0600 root`. devc-vcan has its own `open` handler: it asks the kernel who the
client is (`ConnectClientInfo()` → effective uid) and checks `config/vcan.acl`:

| | chassis `vcan0` | comfort `vcan1` | rear `vcan2` |
|---|---|---|---|
| zgw-gateway (621) | rw | rw | w |
| zgw-ids (622) | r | r | r |
| zgw-comfort (623) | rw (hosts the simulated VCU) | rw | - |
| zgw-cluster (624) | r | r (BCM status) | - |
| zgw-telemetry (625) | r | r | r |
| **zgw-hmi-bridge (626)** | **-** | rw | - |

Anything not listed is refused with `EACCES` and written to the devc-vcan log. So even
a fully compromised `zgw-hmi-bridge`, the only process Android can talk to, cannot open
the chassis bus, not even to listen. The bridge checks this itself at start-up and
refuses to run if it can. `scripts/privcheck.sh` shows all of it on the running target.

**The other doors are closed too.** A bus ACL is worth little if a process can reach
the buses, or the services that decide what is forwarded, some other way:

| Door | Check |
|---|---|
| devc-vcan's UDP feed (the "physical wire" the host tools use) | only datagrams from the host address (`-s`, default `192.168.122.1`) are put on a bus; a local process sending to the port from the target (loopback or own address) is refused and logged |
| Gateway control: quarantine, release, reset | only from the IDS (uid 622) or root; the kernel tells the gateway who is asking (`MsgInfo()` + `ConnectClientInfo()`), the message cannot claim it |
| IDS reports from external sensors | only zgw-hmi-bridge (type `HMI`) and the BCM (type `PLAUSIBILITY`); these types never cause a quarantine |
| Watchdog heartbeats | the pid inside a heartbeat pulse must match the sender the kernel reports, so no process can keep a hung service "alive" |
| Chassis signals seen on the comfort bus | the VCU function, the BCM's crash plausibility and the cluster take chassis signals from the chassis bus only; copies on the comfort bus, where any comfort node can write, are ignored |
| Head-unit client names | control characters and `" \ < > & '` are replaced before a name reaches logs, JSON or the dashboard |

Two things QNX 8.0 taught us, verified on the target:

* `procmgr_ability()` accepts a request to re-allow a **locked** ability and returns
  `EOK`, but nothing changes. So our verification tests the effect, not the return code.
* `MsgSend()` to another user's server needs no ability, but `MsgSendPulse()` does
  (`PROCMGR_AID_CONNECTION`). Without it the watchdog never receives a heartbeat and
  restarts every service every 2 s.

## Fault containment

Every service is a separate process with its own address space; communication is only
by messages. The watchdog sees two failure classes:

* **crash** — the waiter thread's `waitpid()` returns; restart after a 200 ms back-off.
* **hang** — no heartbeat pulse for 500 ms (dead-lock, infinite loop, stopped
  process) — `SIGKILL`, then restart.

If `devc-vcan` restarts, its clients' file descriptors become invalid, they exit with
an error and the watchdog restarts them too: recovery is automatic and ordered.

A hang does not spread. Services ask each other for data with `MsgSend()` under a
kernel timeout (`TimerTimeout()`, 100 ms, `zgw_request()` in `src/common/ipc.c`). When
the gateway is stopped, the cluster, the IDS and the bridge get `ETIMEDOUT`, show
"no data" for the gateway, and keep sending their own heartbeats: only the gateway is
restarted (measured: `zgw-gateway` restarts 1, every other service 0).

## Measurement method

* Timestamps are taken inside QNX (`CLOCK_MONOTONIC`), so host and network jitter are
  excluded; the measured interval is ingress-to-forwarded inside the gateway target.
* The target is QEMU (KVM) inside WSL2 — **nested virtualisation**. The hypervisor
  occasionally deschedules a vCPU for milliseconds, which appears as rare outliers
  (~0.05 % of frames above 1 ms even at the highest priority). These outliers are not
  caused by QNX scheduling and would not appear on real hardware.
* Claims are therefore made **comparatively** on the same target: the same workload
  with and without priorities. See [results.md](results.md).
