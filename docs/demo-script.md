# Demo video script (under 3 minutes)

The hackathon rules require a video **shorter than 3 minutes**, in English,
public on YouTube, showing the project running on its target, with no
third-party trademarks or copyrighted music. This script runs **2:50**.

The timings were rehearsed on the QEMU target. Button names are the
dashboard's (<http://localhost:8080>) unless noted.

## Preparation

| Where | Run |
|---|---|
| WSL terminal 1 | `scripts/vm.sh start`, then `scripts/stack.sh start` |
| WSL terminal 2 | `python3 host/dashboard/server.py` (starts the vehicle simulator) |
| WSL terminal 3 | `python3 host/cluster/server.py` (instrument cluster on <http://localhost:8090>) |
| WSL terminal 4 | `python3 host/hmi/bridge_forward.py` (for the Android app) |
| PowerShell | `emulator -avd zgw_aaos -memory 1536 -no-snapshot -no-boot-anim -writable-system`, then start **ZGW HMI** ([android/README.md](../android/README.md)) |
| WSL terminal 5 (large font) | for `scripts/privcheck.sh` and `pidin` during the recording |

Then, right before recording:

1. Close heavy applications. The QNX VM, the emulator and two browser tabs
   need about 6 GB of free RAM. A host that swaps makes the latency numbers
   worse than they really are.
2. Run `scripts/demo-check.sh --reset` in terminal 5. It checks that the 8
   services run under their own uids, the gateway is prioritised, the host
   servers listen, exactly one simulator runs, and there is enough memory.
   Then it resets statistics, quarantines and the cabin. Wait for
   **Ready to record**.
3. Click once on the cluster page, so that the browser allows the chime sound.
   The hint "click for chime sound" in the corner changes colour.
4. Check that the Android app's connection dot is green.

**Screen layout:** the instrument cluster across the top half; the dashboard
bottom left; the emulator, or terminal 5, bottom right. Then nothing needs
window switching, except the README diagram at 0:20.

## Timeline

| Time | Screen | Do | Say |
|---|---|---|---|
| 0:00–0:20 | Cluster + dashboard, car driving | nothing | "Thieves have stolen cars by unplugging a headlight and injecting CAN messages, because CAN can't tell who sent a frame. And cars now run the brakes and the infotainment on one zonal computer. This is a zonal gateway on QNX 8.0: the brakes always win, attacks are caught, and Android never touches the vehicle." |
| 0:20–0:35 | README diagram, then terminal 5: `scripts/privcheck.sh` | Run privcheck. Point at the uid column, then at the `Permission denied` line. | "Every part is its own QNX process. The CAN driver is a resource manager. Only the watchdog is root; every service has its own uid, and the driver checks every open, so the Android bridge can't even open the chassis bus." |
| 0:35–1:05 | Dashboard latency chart | **CPU overload 15 s**. Halfway: **Naive**. When it ends: **Prioritised**. | "Now a runaway app takes every core. The safety path runs at priority 60: the latency stays flat at tens of microseconds; the load adds no delay. The same software without priorities: seconds of delay, half the frames lost. That is what a real-time OS buys you." |
| 1:05–1:20 | Cluster + dashboard alerts | **Spoof speed** | "An attacker forges the vehicle speed. The IDS sees the bad checksum and the gateway quarantines it. The cluster never shows the fake value: it switches to the wheel speeds and turns amber." |
| 1:20–1:25 | Cluster | **Cabin → Crash** | "A crash: the body controller unlocks every door, hazards on, radio muted for the emergency call." The banner shows the response time. |
| 1:25–1:40 | Cluster | Wait 3 s, **Crash** again (new key cycle), wait 5 s, **Park & walk away** | "About a hundred and fifty microseconds. But that's exactly what a thief wants. The driver parks and walks away..." |
| 1:40–1:50 | Cluster | Wait for the lock lamp (≈ 10 s after Park) | "...the car locks itself. Now the thief forges the crash signal." |
| 1:50–2:00 | Cluster + dashboard alerts | **Fake crash → unlock** | "Valid checksum, valid counters. But a parked, switched-off car can't have crashed. Refused, doors stay locked, plausibility alert." Then **Reset stats**: the car drives again. |
| 2:00–2:28 | **Android app** + cluster | Change the temperature. **Drive → Sport**: the request path lights up and the cluster turns SPORT. Then **Send brake frame** → **DENIED BY QNX**. | "This Android head unit never touches CAN. It talks to one QNX service, the trust boundary. Drive mode: Android only asks, QNX checks, the VCU decides. A hacked Android sends a brake frame: denied, and reported." |
| 2:28–2:38 | Dashboard services table | **Hang gateway** | "If a service hangs, the watchdog misses its heartbeat pulses and restarts only that service, in under a second." |
| 2:38–2:50 | README "Why QNX" table | nothing | "Message passing, resource managers, real-time priorities and kernel-checked identity: all QNX. Open source, with a codelab. Thank you!" |

**If the run is long,** shorten the CPU overload segment to Naive only, then
Prioritised.

**Without the emulator** (low RAM), in the 2:00 segment use the dashboard
buttons **Android HMI → brake** and **Android HMI flood**. They send the same
commands through `host/hmi/zgw_hmi_client.py`; terminal 5 can run
`python3 host/hmi/zgw_hmi_client.py watch` to show the replies.

**Optional extra shots** (for a longer cut or the Devpost gallery):

* **Cabin → Driver belt** while driving: the belt lamp flashes, the chime starts,
  and the banner reads "Fasten seat belt: driver".
* **Cabin → Rear left door** while driving: the door swings open on the outline,
  with a critical banner and a fast chime.
* **Tyre leak (rear right):** after about 25 s the TPMS lamp lights.
* Close the emulator: the cluster keeps running, because it does not depend on
  the head unit.

## What can go wrong

| Symptom | Cause | Fix |
|---|---|---|
| "N missed" on the cluster before any overload | Statistics from earlier, or the host was swapping | Close apps, `scripts/demo-check.sh --reset` |
| Speed fault or E2E alerts without an attack | Two simulators running (a dashboard restart left one behind) | `scripts/demo-check.sh` reports it: `pkill -f zgw_replay.py`, then **Start simulator** |
| No lock lamp after Park | The car was still in a crash state | Press **Reset stats** (new key cycle), then **Park** again |
| No chime | The browser blocks sound until a click | Click the cluster page once |
| Android dot red | `bridge_forward.py` is not running, or the stack was restarted | Start terminal 4 again; the app reconnects by itself |

## Recording

* **Screen recording with a voice-over** is enough; no camera is needed.
  [OBS Studio](https://obsproject.com) records the whole screen and the
  microphone together. Use 1920×1080, 30 fps, MP4.
* Recording the screen first and the voice afterwards is fine too: the
  Clipchamp editor in Windows 11 can add a voice track, trim pauses and burn
  in English subtitles. Keep the final cut under 2:55.
* Hide bookmarks, zoom the browser to 110 %, keep the terminal font large, and
  shrink the emulator window so its text is still readable next to the
  dashboard.
* No background music (or only royalty-free music), and no third-party logos.
* Upload to YouTube as **Public** (unlisted is not enough) and paste the link
  into the Devpost submission.
