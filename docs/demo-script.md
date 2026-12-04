# Demo video script (≤ 3 minutes)

Preparation: VM running, `scripts/stack.sh start`, `python3 host/dashboard/server.py`,
browser on <http://localhost:8080>, a terminal with `scripts/vm.sh ssh` next to it.
Press **Reset stats** before recording.

| Time | Screen | Say / do |
|---|---|---|
| 0:00–0:20 | Dashboard, vehicle driving | "Cars are merging dozens of ECUs into zonal computers. Brakes and infotainment now share one machine. This is a zonal gateway on QNX 8.0 that guarantees the brakes always win — and detects CAN attacks." |
| 0:20–0:45 | Architecture diagram (README) then `pidin -p zgw-gateway -f aenhp` | "Every part is its own QNX process. A virtual CAN driver written as a resource manager exposes three buses as files. The gateway forwards brake and steering frames at priority 60, comfort traffic at 25." Show `rx-chassis 60f`, `fwd-comfort 25f`. |
| 0:45–1:25 | Latency chart. Click **CPU overload 15 s** | "Now a runaway app takes every core at priority 20." Chart stays flat. "Safety latency: tens of microseconds, zero deadline misses." Click **Naive**, wait, **CPU overload** again. "Same software without priorities: seconds of delay, half the frames lost — and even the IDS raises false alarms." |
| 1:25–2:10 | Click **Prioritised**, then attacks | **Spoof speed** → E2E alert, *quarantined*. **Head unit → brake** → FIREWALL: "a hacked infotainment unit cannot reach the brakes". **Bus flood** → FLOOD alert, safety latency unchanged. |
| 2:10–2:35 | Services table | Click **Hang gateway**: state turns *hung*, restarts → 1. "The watchdog receives heartbeat pulses; a hang is detected in half a second and the service restarted. **Crash IDS** — back in a quarter of a second." |
| 2:35–2:50 | Climate + audio cards | Change temperature and volume: "The dashboard is also the head unit — HVAC and audio commands travel as CAN frames to simulated comfort ECUs on QNX; volume follows vehicle speed." |
| 2:50–3:00 | README / repo | "Open source, MIT, every QNX API mapped in qnx-evidence.md. Thanks!" |

Tips: record at 1440×900, hide bookmarks, zoom the browser to 110 %. Keep the
terminal font large. Upload to YouTube (public or unlisted) and paste the link
into the Devpost submission.
