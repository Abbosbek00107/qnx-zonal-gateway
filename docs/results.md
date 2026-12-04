# Results

Measured with [`scripts/bench.sh`](../scripts/bench.sh) on the QEMU x86_64 target
(2 vCPUs, QNX 8.0, KVM inside WSL2). The vehicle simulator feeds ~310 frames/s on
the chassis bus. Each phase lasts 10 s.

**Overload** = `zgw-load -p 20`: one busy thread per CPU at SCHED_FIFO 20, pinned
with a run mask — a runaway infotainment application that never blocks.

## Gateway latency (ingress → forwarded)

| Gateway | Load | Safety avg | Safety p99 | Safety max | Safety deadline misses (1 ms) | Comfort avg | Comfort max |
|---|---|---|---|---|---|---|---|
| prioritised (FIFO 60 / 25) | idle | 60 µs | < 512 µs | 870 µs | **0** / 2545 | 232 µs | 1.0 ms |
| prioritised (FIFO 60 / 25) | overload | 20 µs | < 256 µs | 533 µs | **0** / 3032 | 66 µs | 0.8 ms |
| naive (`-N`, default priority) | idle | 263 µs | < 1 ms | 1.35 ms | 3 / 2533 | 504 µs | 1.3 ms |
| naive (`-N`, default priority) | overload | **1.01 s** | > 0.5 s | **10.0 s** | **835** / 1374 | 1.64 s | 3.3 s |

Raw output: `build/bench/*.txt` after running the script.

### What the numbers show

* **Priorities make the safety path immune to application load.** With the
  overload running on every core, the prioritised gateway still forwarded every
  brake frame with no deadline miss. (It is even faster than idle: busy CPUs never
  enter idle states, so wake-up latency drops.)
* **Without priorities the same software fails completely.** The naive gateway
  shares the CPUs with the runaway thread and loses: frames wait for seconds, and
  **55 % of the chassis frames are lost** — only 1703 of ~3750 were received,
  because the 1024-frame ring of `devc-vcan` overflowed (`overruns` in
  `zgw-candump -s`).
* **A starved gateway also confuses the security layer.** When the naive gateway
  catches up it forwards its backlog in a burst; the IDS sees vehicle-speed frames
  at 7× their period on the comfort bus and quarantines `0x200` and `0x210` — a
  false positive caused purely by missing real-time guarantees.

![Dashboard: prioritised vs naive gateway under the same overload](img/dashboard-overload.png)

*Left half of the chart: prioritised gateway, overload switched on — flat. Right:
naive gateway, same overload — safety latency jumps to seconds, the gap is the
time no frame was forwarded at all.*

## Intrusion detection

Simulator running, each attack for 2 s (`host/attack/zgw_attack.py`):

| Attack | Alert(s) | Gateway response |
|---|---|---|
| `spoof-speed` (no E2E knowledge) | `E2E` checksum mismatch on `0x200` | quarantined (comfort-bound) |
| `spoof-speed --smart` (valid checksum, own counter) | `E2E` alive counter, `RATE` 50 frames/500 ms vs 25 | quarantined |
| `replay` (captured brake frame, 100 Hz) | `E2E` alive counter, `RATE` on `0x100` | reported only (safety id, by policy) |
| `unknown` (OBD request `0x7DF`) | `UNKNOWN_ID` | never forwarded |
| `hu-brake` (head unit sends `0x100` on comfort bus) | `FIREWALL` | dropped by the gateway firewall |
| `flood` (`0x000` at ~6400 fps) | `FLOOD` (top talker 94 %), `UNKNOWN_ID` | reported; safety path: 0 deadline misses |
| simulator stopped | `TIMEOUT` for every periodic message | reported; audio speed compensation falls back |

Detection latency is one frame for E2E violations and ≤ 500 ms (one window) for
rate and flood. The first spoofed frame can reach the comfort bus before the
quarantine takes effect; later ones cannot.

## Fault recovery

| Fault | Detected by | Recovery |
|---|---|---|
| `slay -s SIGSEGV zgw-ids` (crash) | `waitpid()` in the watchdog | restarted after 240 ms |
| `slay -s SIGSTOP zgw-gateway` (hang) | no heartbeat for 557 ms | `SIGKILL` + restart; forwarding resumed ~0.9 s after the hang |

## Reproduce

```bash
scripts/bench.sh 10                          # latency table
python3 host/replay/zgw_replay.py sim &      # traffic
python3 host/attack/zgw_attack.py flood      # any attack
scripts/vm.sh ssh                            # then on QNX:
/data/zgw/bin/zgw-ctl alerts
```
