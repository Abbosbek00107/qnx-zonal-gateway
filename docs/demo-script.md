# Demo video script (≤ 3 minutes)

## Preparation

| Where | Run |
|---|---|
| WSL terminal 1 | `scripts/vm.sh start`, then `scripts/stack.sh start` |
| WSL terminal 2 | `python3 host/dashboard/server.py` (browser on <http://localhost:8080>) |
| WSL terminal 3 | `python3 host/hmi/bridge_forward.py` (for the Android app) |
| WSL terminal 4 | `python3 host/cluster/server.py` (instrument cluster on <http://localhost:8090>) |
| PowerShell | `emulator -avd zgw_aaos -memory 1536 -no-snapshot -no-boot-anim -writable-system`, then start **ZGW HMI** ([android/README.md](../android/README.md)) |
| Extra terminal | `scripts/vm.sh ssh` for `pidin` and `zgw-ctl` |

Before recording:

* Close heavy applications. The QNX VM, the emulator and the browser together
  need about 6 GB of free RAM.
* Check that the app's connection dot is green, then press **Reset stats** on the
  dashboard.

**Screen layout:** instrument cluster across the top, dashboard bottom left,
emulator bottom right. Then nothing needs window switching.

## Timeline

| Time | Screen | Say / do |
|---|---|---|
| 0:00–0:20 | Dashboard, vehicle driving | "Cars are merging dozens of ECUs into zonal computers, so brakes and infotainment now share one machine. This is a zonal gateway on QNX 8.0. It guarantees that the brakes always win, and it detects CAN attacks." |
| 0:20–0:40 | Architecture diagram (README), then `pidin -p zgw-gateway -f aenhp` | "Every part is its own QNX process. A virtual CAN driver, written as a resource manager, exposes three buses as files. The gateway forwards brake and steering at priority 60 and comfort traffic at 25." Show `rx-chassis 60f` and `fwd-comfort 25f`. |
| 0:40–1:15 | Latency chart. Click **CPU overload 15 s** | "Now a runaway app takes every core at priority 20." The chart stays flat. "Safety latency stays at tens of microseconds, with zero deadline misses." Click **Naive**, wait, then **CPU overload** again. "The same software without priorities: seconds of delay, half the frames lost, and even false IDS alarms." Click **Prioritised**. |
| 1:15–1:45 | Dashboard attacks + cluster | **Spoof speed** → E2E alert, *quarantined*. Point at the cluster: "The driver display runs on QNX. The forged speed never reaches it: it switches to the ESC wheel speeds and turns amber." **Bus flood** → FLOOD alert, safety latency unchanged. |
| 1:45–2:25 | **Android app** (right) + dashboard | "Real cockpits run Android in its own VM. Here is an Android Automotive head unit. It never touches CAN; it talks to one QNX service, the trust boundary." Change the temperature in the app; the dashboard follows. Open **Drive**, tap **Sport**: the request path lights up stage by stage and the cluster turns SPORT. "Drive mode is a powertrain function: Android only asks, QNX checks twice, the VCU decides." "Now pretend Android is hacked." Tap **Send brake frame** → **DENIED BY QNX**, and an HMI alert appears on the dashboard. Tap **Command burst** → most commands are rate-limited. "Android can ask for comfort. It can never reach the brakes." Close the emulator: the cluster keeps showing the speed. |
| 2:25–2:50 | Services table | Click **Hang gateway**: the state turns *hung*, and restarts goes to 1. "The watchdog receives heartbeat pulses. A hang is detected in under a second and the service is restarted. **Crash IDS**: back in a quarter of a second." |
| 2:50–3:00 | README / repo | "It's open source under MIT, and every QNX API is mapped in qnx-evidence.md. Thanks!" |

If time is short, drop **Bus flood** (1:15–1:45). Do not drop the Android
segment: it is the only part that shows the infotainment-to-vehicle trust
boundary.

**Fallback without the emulator** (low RAM): in the 1:45 segment, use the
dashboard buttons **Android HMI → brake** and **Android HMI flood**. They send
the same commands through `host/hmi/zgw_hmi_client.py`. A terminal running
`python3 host/hmi/zgw_hmi_client.py watch` shows the replies.

## Recording tips

* Record at 1440×900, hide bookmarks, and zoom the browser to 110 %.
* Keep the terminal font large.
* Shrink the emulator window so its text is still readable next to the
  dashboard.
* Upload to YouTube (public or unlisted) and paste the link into the Devpost
  submission.
