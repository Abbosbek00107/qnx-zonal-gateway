# QNX usage evidence

This file maps each QNX-specific technology to the exact place it is used, so
reviewers can verify the QNX connection quickly.

| QNX technology | API / file | Where | Purpose |
|---|---|---|---|
| QNX SDP 8.0 toolchain | `qcc -Vgcc_ntox86_64` | `Makefile` | Cross-compiles every component for QNX 8.0 |
| System page | `_syspage_ptr`, `SYSPAGE_ENTRY(qtime)` | `src/zgw-info/main.c` → `print_system_info()` | CPU count, cycle-counter frequency |
| Kernel clock | `ClockPeriod()` | `src/zgw-info/main.c` → `print_system_info()` | Reads the kernel tick resolution |
| Cycle counter | `ClockCycles()` | `src/zgw-info/main.c` → `run_jitter_test()` | Low-overhead elapsed-time measurement |
| High-resolution timers | `TIMER_PRECISE` | `src/zgw-info/main.c` → `run_jitter_test()` | Wake on the exact deadline instead of the next tick |
| Real-time scheduling | `pthread_setschedparam(SCHED_FIFO)` | `src/zgw-info/main.c` → `set_priority()` | Priority-based wake-up tests |
| Resource manager | `dispatch_create()`, `resmgr_attach()`, `dispatch_block()`, `dispatch_handler()` | `src/devc-vcan/main.c` → `main()` | Registers `/dev/vcan0` in the QNX path space |
| POSIX I/O via messages | `iofunc_func_init()`, `iofunc_read_verify()`, `iofunc_write_verify()`, `resmgr_msgget()`, `SETIOV` | `src/devc-vcan/main.c` → `vcan_io_read()`, `vcan_io_write()` | Clients use plain `open/read/write`; the kernel delivers them as messages |
| Custom OCB / attribute | `IOFUNC_OCB_T`, `IOFUNC_ATTR_T`, `iofunc_funcs_t.ocb_calloc/ocb_free`, `iofunc_mount_t` | `src/devc-vcan/main.c` → `vcan_ocb_calloc()` | Per-open read position on a broadcast bus; one attr per bus `/dev/vcanN` |
| Deferred reply (blocking read) | `_RESMGR_NOREPLY`, `MsgReply()`, `MsgError()` | `src/devc-vcan/main.c` → `vcan_io_read()`, `bus_push()` | Readers stay REPLY-blocked in the kernel until a frame arrives — zero CPU while idle |
| Unblock handling | `io_funcs.unblock`, `_PULSE_CODE_UNBLOCK` | `src/devc-vcan/main.c` → `vcan_io_unblock()` | Ctrl-C / timeouts release a blocked reader with `EINTR` |
| Device control | `io_funcs.devctl`, `__DIOF`, `iofunc_devctl_default()`, `MsgReplyv()` | `src/devc-vcan/main.c` → `vcan_io_devctl()` | Bus statistics (`zgw-candump -s`) |
| Thread priorities | `pthread_attr_setschedpolicy(SCHED_FIFO)` | `src/devc-vcan/udp_feed.c` → `vcan_udp_start()` | Network ingress (the "RX interrupt") runs at its own priority |
| Named services | `name_attach()`, `name_open()`, `name_close()` | `src/zgw-gateway/main.c` → `main()`, `src/zgw-ids/main.c`, `src/zgw-watchdog/main.c`, `src/common/ipc.c` → `zgw_request()` | Services find each other via `/dev/name/local/zgw-*` |
| Synchronous message passing | `MsgSend()`, `MsgReceive()`, `MsgReply()`, `MsgError()` | `src/zgw-gateway/main.c` → `serve()`, `src/zgw-ids/main.c` → `raise_alert()`, `src/zgw-ctl/main.c` | Statistics, quarantine requests, alerts, service status |
| Priority inheritance (message-driven) | server thread runs at client priority | `src/zgw-ids/main.c` → `raise_alert()` → gateway `serve()` | A FIFO 50 IDS quarantine request is served at 50, a FIFO 22 telemetry poll at 22 |
| Connect / disconnect handling | `_IO_CONNECT`, `_PULSE_CODE_DISCONNECT`, `ConnectDetach()` | `serve()` in gateway, IDS, watchdog | Correct life cycle of `name_open()` clients |
| Pulses | `MsgSendPulse()`, `MsgReceivePulse()`, `struct _pulse` | `src/common/ipc.c` → `zgw_heartbeat_beat()`, `src/zgw-watchdog/main.c` | Non-blocking heartbeats; a service can never block on the watchdog |
| Timers delivering pulses | `timer_create()` + `SIGEV_PULSE_INIT`, `ConnectAttach(_NTO_SIDE_CHANNEL)` | `src/common/ipc.c` → `zgw_start_tick_timer()` | 100 ms periodic tasks in gateway, IDS, comfort ECUs, telemetry, watchdog |
| SCHED_FIFO priority design | `pthread_setschedparam()` | `src/common/util.c` → `zgw_set_fifo_priority()`; ladder in `docs/architecture.md` | Safety path 60 > IDS 50 > comfort 25 > applications 20 |
| Priority-inheriting mutexes | `pthread_mutex_t` (QNX default protocol) | `src/zgw-gateway/main.c` (`stats_lock`, `q_lock`, `cq_lock`) | No unbounded priority inversion between FIFO 60 and FIFO 25 threads |
| Process supervision | `posix_spawn()` with `POSIX_SPAWN_SETSCHEDULER`, `waitpid()` | `src/zgw-watchdog/main.c` → `spawn_service()`, `waiter_thread()` | Crash and hang recovery |
| Thread names | `pthread_setname_np()` | `src/common/util.c` → `zgw_name_thread()` | `pidin` shows `rx-chassis 60f`, `fwd-comfort 25f`, … |
| CPU affinity | `ThreadCtl(_NTO_TCTL_RUNMASK)` | `src/zgw-load/main.c` → `burn()` | Overload exactly one busy thread per core |
| Sockets | `socket()`, `recv()`, `sendto()`, `accept()` (`-lsocket`) | `src/devc-vcan/udp_feed.c`, `src/zgw-telemetry/main.c`, `src/zgw-hmi-bridge/main.c`, `src/zgw-cluster/main.c` | Host replay in, dashboard telemetry out, Android head-unit TCP API, cluster display stream |
| Sensor to IDS reporting | `MsgSend()` `ZGW_MSG_IDS_REPORT` | `src/zgw-hmi-bridge/main.c` → `report()`, `src/zgw-ids/main.c` → `serve()` | The head-unit bridge raises HMI alerts in the IDS, served at the bridge priority |
| Crash-safe persistence | `open()`, `fsync()`, `rename()` | `src/zgw-cluster/main.c` → `odo_save()` | Odometer survives crashes, watchdog restarts and reboots (old or new value, never half-written) |
| Ability control | `procmgr_ability()` with `PROCMGR_ADN_ROOT/NONROOT`, `PROCMGR_AOP_DENY/ALLOW/LOCK/SUBRANGE` | `src/common/privilege.c` → `zgw_drop_root()` | Each service keeps priority 1..63, precise timers and pulses; 42 system abilities denied and locked in both domains |
| Dropping root | `setgroups()`, `setgid()`, `setuid()` + fail-closed checks (`pathmgr_symlink()`, `ThreadCtl(_NTO_TCTL_IO)`) | `src/common/privilege.c` → `zgw_drop_root()`, called from every service's `main()` | Only the watchdog stays root; services run as uid 620-626 |
| Client credentials in a resource manager | `connect_funcs.open`, `ConnectClientInfo()`, `iofunc_ocb_attach()` | `src/devc-vcan/main.c` → `vcan_open()`, `src/devc-vcan/acl.c` | Per-bus read/write policy by caller uid (`config/vcan.acl`); refusals logged |
| Sandbox self-check | `open("/dev/vcan0")` must fail with `EACCES` | `src/zgw-hmi-bridge/main.c` → `main()` | Android's door refuses to run if it could reach the safety bus |
| Least-privilege bus access | `open("/dev/vcan0", O_RDONLY)` + ACL `r` | `src/zgw-cluster/main.c` → `main()`, `config/vcan.acl` | The cluster can read the chassis bus but can never transmit on it |
| Event-driven safety reaction | blocking `read()` on `/dev/vcan1` (deferred `MsgReply`), immediate `write()`, `MsgSend` to the IDS | `src/zgw-comfort/main.c` → `handle()`, `crash_input()` | The BCM wakes on the forwarded crash frame and unlocks within 145 µs of the confirming frame; an implausible crash is reported to the IDS |
| Kernel-verified sender identity | `MsgInfo()` + `ConnectClientInfo()` on a received message or pulse | `src/common/ipc.c` → `zgw_sender()`, `src/zgw-gateway/main.c` → `serve()`, `src/zgw-ids/main.c`, `src/zgw-watchdog/main.c` | Only the IDS (or root) can quarantine or release ids; only the two sensors can report; heartbeats cannot be forged for another pid |
| Bounded message passing | `TimerTimeout(_NTO_TIMEOUT_SEND \| _NTO_TIMEOUT_REPLY)` before `MsgSend()` | `src/common/ipc.c` → `zgw_request()` | A hung gateway cannot stall its clients; only the faulty service is restarted |
| QEMU system image | `mkqnximage --type=qemu` | `scripts/vm.sh` | Reproducible QNX 8.0 target |
| Remote debugging | `pdebug`, `ntox86_64-gdb`, `target qnx` | `scripts/debug-server.sh`, `.vscode/launch.json` | Source-level debugging on the target |

## See it on the target

```sh
pidin -p zgw-gateway -f aenhp     # thread names and priorities: rx-chassis 60f, fwd-comfort 25f
pidin -p zgw-candump              # reader threads REPLY-blocked on devc-vcan
ls /dev/name/local                # zgw-gateway  zgw-ids  zgw-watchdog
zgw-ctl stats | alerts | services # message-passing clients
pidin -F "%a %U %N"               # every service except the watchdog runs as uid 620-626
on -u 626:626 zgw-cansend 0 100#FFFF000000000000   # as the HMI bridge: Permission denied
```

From the host, `scripts/privcheck.sh` runs the same checks and prints the policy.
