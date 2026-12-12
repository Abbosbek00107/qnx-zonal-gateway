# Instrument cluster (`zgw-cluster`)

In a production cockpit the driver display (speed, gear, warning lamps) runs on
the **safety OS**, separate from infotainment. If Android freezes or reboots,
the driver still sees the speed. `zgw-cluster` is that service on QNX. It
decides **what may be shown**. The browser page only draws it.

![Cluster while driving](img/cluster.png)

```
 vcan0 (chassis) ──read-only──► zgw-cluster (FIFO 45) ──UDP 29538, 20 Hz──► host/cluster/server.py ──SSE──► browser :8090
                                   │ MsgSend GW_GET_STATS / IDS_GET_STATS
                                   ▼
                          zgw-gateway, zgw-ids  (quarantine list, alerts)
```

## Display rules

Every rule is enforced on QNX, in `src/zgw-cluster/main.c`. The renderer has
no vehicle logic.

| Rule | How |
|---|---|
| Speed only from a trusted source | `ECM_Vehicle` (0x200) is used only if its E2E checksum is valid, the alive counter advances by one, it is fresh (< 200 ms), and the gateway has not quarantined `0x200`. |
| Redundant fallback | If the ECM speed cannot be trusted, the cluster uses the ESC wheel speeds (0x120, safety domain) and marks the value **backup source** (amber arc). |
| Never show stale data | Each signal group has a freshness limit (3 × period). Stale groups become `null` and the page shows `--`. If QNX itself goes silent for 600 ms, the page shows **No signal from QNX**. |
| Warning lamps decided on QNX | READY, brake, ABS, low tyre pressure (< 1.9 bar), security (a new IDS *attack* alert in the last 10 s; `TIMEOUT` is a fault, not an attack), speed-source fault, low fuel. |
| Seat-belt reminder | From `SRS_Status` (0x250), in the spirit of Euro NCAP. With READY on, an unbuckled driver, or an occupied passenger seat without a belt, lights the lamp. From 25 km/h the lamp flashes and a chime sounds; after 30 s the chime gets faster. Once triggered it stays on until the belt is buckled, even if the car slows down. No SRS data counts as unbuckled (fail-safe). |
| Door ajar | From `ZCU_DoorStatus` (0x260), sent by the front zone controller. An open door or tailgate swings open on the car outline. Standing still it is an amber notice. From 5 km/h, or with no trusted speed, it is a critical warning with a fast chime. |
| Chime | `zgw-cluster` sends only the chime level (off, slow, fast). The page plays it after one click, because browsers block sound until the user interacts. |
| Post-crash | The cluster also listens (read-only) to the comfort bus for `BCM_Status`. It shows what the body controller actually did: the critical banner "CRASH · doors unlocked · hazard lights on · audio muted · BCM responded in N ms · emergency call", the flashing hazard lamp, and the lock lamp. The chime is muted for the emergency call. |
| Hybrid state | `HybridMode` in `VCU_Powertrain`: **EV** (electric only), **Hybrid** (the engine helps at high power) or **Charging** (below 25 % the engine recharges the battery to 60 %). |
| Trip computer | Drive time, distance, average speed and energy (kWh/100 km, regeneration counted negative). These are integrated from the trusted speed only. A new trip starts when READY comes on. Energy is shown after the first kilometre, because shorter distances give meaningless figures. |
| Crash-safe odometer | The odometer is persisted every 100 m or 10 s with `write` + `fsync` + `rename` (atomic), so the file holds the old or the new value, never a half-written one. It survives a crash, a watchdog restart or a reboot. |
| Least privilege | `/dev/vcan0` is opened `O_RDONLY`, and `config/vcan.acl` grants uid 624 read only: the cluster can never transmit on the chassis bus. |
| Scheduling | FIFO 45: above the comfort ECUs (40) and the head-unit bridge (24), below the IDS (50) and the safety path (60). Supervised by `zgw-watchdog` with heartbeats. |

## New CAN messages

These are defined in `data/dbc/zgw_demo.dbc` and `config/routes.conf`.

| Id | Name | Period | Signals |
|---|---|---|---|
| `0x230` | `VCU_Powertrain` | 100 ms | gear lever P/R/N/D, READY, battery SOC, EV range, fuel range, motor power (kW, negative = regeneration), hybrid mode (EV / Hybrid / EngineCharging) |
| `0x240` | `TPMS_Status` | 500 ms | pressure and temperature of all four tyres |
| `0x250` | `SRS_Status` | 100 ms | driver belt, passenger belt, passenger seat occupied (airbag unit) |
| `0x260` | `ZCU_DoorStatus` | 100 ms | four doors and the tailgate (front zone controller), forwarded to the BCM |
| `0x050` | `SRS_Crash` | 20 ms, E2E | crash detected, crash type; safety path to the BCM |
| `0x350` | `BCM_Status` (extended) | 100 ms + at once on a crash | crash response active, hazard lights, response time (µs) |

The simulator produces these messages. When it starts, the driver opens the door,
gets in and buckles up, and the car moves off only after D is selected.
`zgw_replay.py sim --leak RR` adds a slow puncture; the dashboard button **Tyre
leak (rear right)** starts the same scenario. The dashboard's **Cabin** buttons
open and close a door or the tailgate, unbuckle the driver, or seat an unbuckled
passenger, while the simulation keeps running. **Park & walk away** stops the
car, switches READY off and lets the driver get out (the BCM then locks the
car). **Crash** reports a frontal crash. Pressing either button again starts a
new key cycle.

## Run it

```bash
python3 host/cluster/server.py      # http://localhost:8090  (F11 for full screen)
```

`zgw-cluster` is started by the watchdog together with the rest of the stack
(`config/services.conf`). Debug helpers:

* `curl localhost:8090/latest` prints the latest frame from QNX.
* `http://localhost:8090/?snapshot` renders one frame without streaming, for
  screenshots.

## Measured on the QEMU target (Dec 2026)

| Scenario | What the cluster did |
|---|---|
| Normal drive | Speed from `ECM · E2E verified`. The trip computer and odometer advanced, and the gateway showed `prioritised · 0 missed`. |
| `spoof-speed` attack (forged `0x200` frames) | 250 forged frames were rejected within 2 s. `0x200` was quarantined by the IDS, and the speed switched to the ESC wheel speeds (amber arc). The security lamp and the banner "Network attack detected (E2E)" appeared. No forged value reached the display. |
| `sim --leak RR` | The rear-right tyre dropped below 1.9 bar after about 25 s. The TPMS lamp lit, the tyre turned amber, and the banner read "Low tyre pressure: rear right". |
| `slay zgw-cluster` | The watchdog restarted it. The odometer continued from the saved value (12 480.3 km → 12 482 km, not reset). |
| Android emulator closed | No effect: the cluster does not depend on the head unit. |
| Start of a drive | Door open at standstill (amber), READY with the belt lamp lit, belt buckled, D selected, then the car moves off in EV. |
| Driver unbuckles at 78 km/h | The belt lamp flashed, the slow chime started, and the banner read "Fasten seat belt: driver". |
| Rear left door opened at 80 km/h | Critical banner "Door open while driving: rear left", the door swung open on the outline, fast chime. |
| Crash at 60 km/h | Banner "CRASH · doors unlocked · hazard lights on · audio muted · BCM responded in 21.9 ms", the hazard lamp flashed, the lock lamp went out, the chime stopped. |

![Cluster during a speed-spoofing attack](img/cluster-attack.png)

![Cluster: rear left door opened while driving, driver unbuckled, EV mode](img/cluster-cabin.png)

![Cluster after a crash: doors unlocked, hazard lights, BCM response time](img/cluster-crash.png)
