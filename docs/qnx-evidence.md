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
| QEMU system image | `mkqnximage --type=qemu` | `scripts/vm.sh` | Reproducible QNX 8.0 target |
| Remote debugging | `pdebug`, `ntox86_64-gdb`, `target qnx` | `scripts/debug-server.sh`, `.vscode/launch.json` | Source-level debugging on the target |

*Rows are added as each component lands (resource manager, message passing, pulses, …).*
