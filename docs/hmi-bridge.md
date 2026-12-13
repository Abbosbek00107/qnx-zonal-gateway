# Head-unit bridge (`zgw-hmi-bridge`)

Production cockpits often run the infotainment OS (Android) in its own VM or on
its own SoC. It reaches the vehicle only through a narrow network service that
belongs to the safety side. `zgw-hmi-bridge` is that service on QNX: it is the
**trust boundary** between an Android head unit and the CAN network.

```
 Android HMI app ──TCP 29540 (text lines)──► zgw-hmi-bridge ──HU_* frames──► vcan1 (comfort)
                 ◄──STATE {json}, 5 Hz──────  FIFO 24        ◄──status──────  vcan1
                                                 │ MsgSend IDS_REPORT
                                                 ▼
                                              zgw-ids  (alert type HMI)
```

## Security design

| Measure | How |
|---|---|
| Semantic API | The app sends `HVAC temp=21.5`, not CAN frames. The bridge builds the frame, so the app cannot choose the CAN id. |
| Range checks | Every field is range-checked (temperature 16–30 °C, fan 0–7, volume 0–40, …). Anything else gets `ERR`. |
| Raw allowlist | `RAW` frames are accepted only for the head-unit ids `0x310` and `0x330`. Any other id is denied, gets `DENY`, and is reported to the IDS. |
| Rate limit | Token bucket per client: 10 commands/s, burst 20. Floods get `DENY RATE` and are reported. |
| Input limits | Lines are capped at 256 bytes and at most 4 clients can connect. An over-long line closes the connection. |
| Least privilege | After start-up the bridge runs as uid 626 with 42 system abilities denied and locked. devc-vcan grants uid 626 the comfort bus only: opening the chassis bus fails with `EACCES`, even read-only. The bridge checks this at start-up and refuses to run otherwise. See [architecture](architecture.md#least-privilege). |
| Defence in depth | Permissive mode (`-P`) turns the allowlist off. A forged brake frame then reaches vcan1, where the gateway firewall drops it and the IDS raises `FIREWALL`. |
| Scheduling | FIFO 24 sits below the comfort path (25) and the safety path (60). A busy HMI can never delay brake traffic. |
| Supervision | The bridge sends heartbeats to `zgw-watchdog` and is restarted if it crashes or hangs. |

## Protocol

There is one command per line. Replies start with `OK`, `DENY` or `ERR`, and
`STATE` lines are pushed every 200 ms.

```
HELLO <name>                 -> OK HELLO zgw-hmi-bridge 0.1.0
HVAC [temp=16..30] [fan=0..7] [ac=0|1] [recirc=0|1] [mode=0..3]
AUDIO [vol=0..40] [mute=0|1] [comp=0|1] [src=0..7] [bass=-10..10] [treble=-10..10]
DRIVE mode=eco|comfort|sport -> OK DRIVE requested <mode>  (the VCU decides, see STATE drive)
BODY [auto_lights=0|1] [drl=0|1] [welcome=0|1] [ambient=0..10] [auto_lock=0|1]
     [mirror_fold=0|1] [child_lock=0|1] [dimmer=1..10]   -> OK BODY ...  (HU_BodyRequest 0x360 to the BCM)
MEDIA play|pause|toggle|next|prev|track=0..5             -> OK MEDIA ...  (HU_MediaRequest 0x370 to the audio ECU)
RAW <id>#<hex>               -> only 310 / 330
PING                         -> PONG

STATE {"speed":30.9,
       "hvac":{"cabin":24.5,"target":21.0,"fan":4,"ac":1,"recirc":0,"mode":0,"comp_w":1500},
       "audio":{"vol":14,"mute":0,"comp":1,"src":1,"eff":15,"bass":0,"treble":0,
                "track":2,"playing":1,"pos":41.3},
       "drive":{"mode":2,"result":1,"count":3},
       "vehicle":{"gear":"D","ready":1,"soc":69.0,"range_ev":114,"range_fuel":366},
       "tpms":[2.32,2.32,2.42,2.42],
       "body":{"auto_lights":1,"drl":1,"welcome":1,"ambient":6,"auto_lock":1,"mirror_fold":0,
               "child_lock":0,"locked":1,"dimmer":8,"crash":0,"hazard":0,"crash_us":0},
       "gw":{"safety_avg_us":56.1,"safety_max_us":854.0,"miss":0,"quarantined":0,"firewall_drops":0},
       "ids":{"alerts":76,"hmi":5,"learning":0},
       "bridge":{"accepted":27,"denied":49,"rate_limited":40,"clients":1,"permissive":0,"last_deny":"…"}}
```

In `STATE`, a field is `null` when its source has been silent for more than
500 ms. For example, `"speed": null` means the gateway quarantined the speed
message. The HMI must show "no data" instead of an old value.

## Body settings

`BODY` changes the convenience settings of the body controller (BCM, simulated
in `zgw-comfort` on the comfort bus). The bridge range-checks every value and
builds `HU_BodyRequest` (0x360) itself. The BCM reports its state in
`BCM_Status` (0x350, every 100 ms), which comes back as `body` in `STATE`:

* `locked` is the BCM's own decision. With `auto_lock` on, it locks the doors
  above 15 km/h and unlocks them in P.
* `dimmer` is the display illumination level. The head unit asks for a level
  and then follows the value the BCM reports.
* `crash`, `hazard` and `crash_us` are the BCM's post-crash response: doors
  unlocked, hazard lights on, and how long the BCM took (µs). The app shows
  "CRASH · hazard on" in its status bar while it lasts.

The app never keeps a setting locally. A switch moves only when the ECU
reports the new state.

## Media player

The player runs in the audio ECU (`zgw-comfort`), not in the app. `MEDIA`
becomes `HU_MediaRequest` (0x370: command, track). The ECU keeps the track,
play/pause state and position and moves to the next track when one ends. It
reports them in bytes 5–7 of `AUDIO_Status` (0x320), which come back as
`track`, `playing` and `pos` (seconds) in `STATE` `audio`. The app holds only
the titles and cover colours of the six demo tracks. When the audio ECU goes
silent, the player shows that instead of a position.

## Drive mode: a request that crosses domains

Drive mode is a powertrain function, so the head unit may only *ask* for it.
The request passes through three checks:

```
Android  DRIVE mode=sport
  -> zgw-hmi-bridge   semantic command, range check, rate limit      -> HU_DriveModeRequest 0x340 on vcan1
  -> zgw-gateway      request route (routes.conf: 0x340 src 1 dst 0): exact value 0..2,
                      4 requests/s, everything else dropped as a firewall drop
  -> VCU (zgw-comfort, chassis bus)  refuses when not READY, during ABS braking,
                      or Sport below 15 % battery                    -> VCU_DriveMode 0x234 (100 ms)
  <- 0x234 is forwarded back to vcan1 (STATE "drive") and read by zgw-cluster (shown on the cluster)
```

`drive.result` in `STATE` is 1 accepted, 2 not READY, 3 battery low, 4 braking.
`drive.count` increments with every request the VCU handles. The app uses it to
match a request with its answer, and to show where a request was stopped:
bridge, gateway or VCU.

## Android app

[`android/`](../android/) contains the head-unit app that speaks this protocol:
an Android Automotive app with climate and audio controls and a live
trust-boundary view that flashes each verdict. It runs in the Android emulator
next to the QNX VM; `host/hmi/bridge_forward.py` connects the two. Build and run
instructions are in [android/README.md](../android/README.md).

## Try it

```bash
python3 host/hmi/zgw_hmi_client.py watch
python3 host/hmi/zgw_hmi_client.py send "HVAC temp=21 fan=4" "AUDIO vol=14"
python3 host/hmi/zgw_hmi_client.py attack raw-brake   # compromised head unit
python3 host/hmi/zgw_hmi_client.py attack flood
python3 host/hmi/zgw_hmi_client.py attack fuzz
```

Measured on the QEMU target (Dec 2026):

| Attack | Result |
|---|---|
| `raw-brake` | `0x100`, `0x110` and `0x120` were denied and three HMI alerts were raised. A legitimate `0x310` still worked. |
| `flood` | Of 60 back-to-back commands, 20 were accepted (the burst) and 40 were rate-limited. |
| `fuzz` | 8 out of 8 malformed or out-of-range commands were refused. |

The safety path was not affected: average latency was about 56 µs.
