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
| Trip computer | Drive time, distance, average speed and energy (kWh/100 km, regeneration counted negative). These are integrated from the trusted speed only. A new trip starts when READY comes on. |
| Crash-safe odometer | The odometer is persisted every 100 m or 10 s with `write` + `fsync` + `rename` (atomic), so the file holds the old or the new value, never a half-written one. It survives a crash, a watchdog restart or a reboot. |
| Least privilege | `/dev/vcan0` is opened `O_RDONLY`: the cluster can never transmit on the chassis bus. |
| Scheduling | FIFO 45: above the comfort ECUs (40) and the head-unit bridge (24), below the IDS (50) and the safety path (60). Supervised by `zgw-watchdog` with heartbeats. |

## New CAN messages

These are defined in `data/dbc/zgw_demo.dbc` and `config/routes.conf`. They
stay on the chassis bus (`dst -`), so the gateway does not forward them.

| Id | Name | Period | Signals |
|---|---|---|---|
| `0x230` | `VCU_Powertrain` | 100 ms | gear lever P/R/N/D, READY, drive mode (Eco/Comfort/Sport), battery SOC, EV range, fuel range, motor power (kW, negative = regeneration) |
| `0x240` | `TPMS_Status` | 500 ms | pressure and temperature of all four tyres |

The simulator produces both messages. `zgw_replay.py sim --leak RR` adds a slow
puncture. The dashboard button **Tyre leak (rear right)** starts the same
scenario.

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

![Cluster during a speed-spoofing attack](img/cluster-attack.png)
