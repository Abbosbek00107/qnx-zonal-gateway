# Demo video script (3 minutes)

The timings below were rehearsed on the QEMU target. Button names are the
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
window switching, except the README diagram at 0:15.

## Timeline

| Time | Screen | Do | Say |
|---|---|---|---|
| 0:00–0:15 | Cluster + dashboard, car driving | nothing | "Cars are merging dozens of ECUs into a few zonal computers, so the brakes and the infotainment now share one machine. This is a zonal gateway on QNX 8.0: the brakes always win, CAN attacks are detected, and Android can never touch the vehicle." |
| 0:15–0:35 | README diagram, then terminal 5: `scripts/privcheck.sh` | Run privcheck. Point at the uid column, then at the `Permission denied` line. | "Every part is its own QNX process. A virtual CAN driver, written as a resource manager, exposes three buses as files. Only the watchdog stays root: every service drops to its own uid with `procmgr_ability`. The bus driver checks every open against a policy, so the Android bridge, uid 626, can't even open the chassis bus." |
| 0:35–1:10 | Dashboard latency chart | **CPU overload 15 s**. While it runs: **Naive**, then, when the first run ends, **CPU overload** again. Back to **Prioritised**. | "Now a runaway app takes every core at priority 20. The safety path runs at 60: the latency stays at tens of microseconds, with zero deadline misses. The same software without priorities: seconds of delay, half the frames lost." |
| 1:10–1:30 | Cluster + dashboard alerts | **Spoof speed** | "An attacker on the bus forges the vehicle speed. The IDS sees the bad checksum and the gateway quarantines it. The driver display runs on QNX too: the forged speed never reaches it. It switches to the wheel speeds and turns amber." |
| 1:30–1:35 | Cluster | **Cabin → Crash** | "Now a crash. The airbag unit reports it; the body controller on QNX unlocks every door, switches the hazard lights on and mutes the radio for the emergency call." The banner shows the response time. |
| 1:35–1:50 | Cluster | Wait 3 s, **Crash** again (new key cycle), wait 5 s, **Park & walk away** | "That took about a hundred and fifty microseconds after the confirming frame. But the same function is what a thief wants. The driver parks and walks away..." |
| 1:50–2:00 | Cluster | Wait for the lock lamp (≈ 10 s after Park) | "...the car locks itself. Now the thief forges the crash signal." |
| 2:00–2:10 | Cluster + dashboard alerts | **Fake crash → unlock** | "The checksum is right and the counters are consecutive, so the end-to-end protection is fooled. But the body controller asks a second question: a parked, switched-off car can't have crashed. Refused, the doors stay locked, and the IDS raises a plausibility alert." Then **Reset stats**: the car drives again. |
| 2:10–2:40 | **Android app** + cluster | Change the temperature. **Drive → Sport**: the request path lights up and the cluster turns SPORT. Then **Send brake frame** → **DENIED BY QNX**. | "Real cockpits run Android in its own VM. This head unit never touches CAN: it talks to one QNX service, the trust boundary. Drive mode is a powertrain function: Android only asks, QNX checks twice, the VCU decides. A hacked Android sends a brake frame: denied, and reported." |
| 2:40–2:52 | Dashboard services table | **Hang gateway** | "If a service hangs, the watchdog notices the missing heartbeat pulses within a second and restarts it." |
| 2:52–3:00 | README / repo | nothing | "Open source under MIT, with a codelab on writing a QNX resource manager. Thanks!" |

**If the run is long,** shorten the CPU overload segment: skip the
prioritised run and show only Naive, then Prioritised.

**Without the emulator** (low RAM), in the 2:10 segment use the dashboard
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

## Recording tips

* Record at 1440×900, hide bookmarks, and zoom the browser to 110 %.
* Keep the terminal font large.
* Shrink the emulator window so its text is still readable next to the
  dashboard.
* Upload to YouTube (public or unlisted) and paste the link into the Devpost
  submission.
