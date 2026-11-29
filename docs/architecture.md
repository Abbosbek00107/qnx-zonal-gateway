# Architecture

> Living document — updated as components are implemented.

## Goals

1. **Deterministic routing.** Safety-domain frames (brake, steering) keep a bounded
   gateway latency regardless of load in other domains.
2. **Intrusion detection.** Detect and block forged, replayed or flooding CAN
   traffic in real time.
3. **Fault containment.** A crash in a non-critical service never affects the
   safety path, and failed services are restarted automatically.

## Processes

| Process | Role | Scheduling |
|---|---|---|
| `devc-vcan` | Resource manager exposing virtual CAN buses as `/dev/vcan*`; fed from the host over UDP (log replay / attack injection) | FIFO, high |
| `zgw-gateway` | Receives frames, decodes them with a DBC-derived table, routes them to domains | FIFO, highest app priority |
| `zgw-ids` | Per-ID period/jitter model, payload plausibility, flood detection | FIFO, high |
| `zgw-watchdog` | Heartbeat pulses from every service, restart on timeout | FIFO, highest |
| comfort services (HVAC, audio) | Non-critical consumers | RR, low |

## Why QNX

- Microkernel: drivers and services are separate processes — a fault is contained
  to that process.
- Synchronous message passing with priority inheritance: a high-priority client
  is never blocked by a low-priority server.
- Resource managers: a virtual CAN device looks like a normal POSIX file to clients.
- Pulses: lightweight, non-blocking notifications for heartbeats and timers.

## Measurement plan

Absolute timing inside nested virtualisation (QEMU in WSL2 under Hyper-V) is
noisy, so every claim is shown **comparatively** on the same target: safety-path
latency with and without heavy load in other domains. Absolute numbers are
reported for real hardware (Raspberry Pi 5) when available.
