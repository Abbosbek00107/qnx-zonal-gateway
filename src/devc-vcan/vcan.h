/*
 * vcan.h - internal interface between the parts of devc-vcan.
 *
 *   main.c      resource manager: /dev/vcanN, rings, blocking reads, devctl
 *   udp_feed.c  network ingress: host replay/attack tools -> bus
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DEVC_VCAN_H
#define DEVC_VCAN_H

#include <stddef.h>
#include <stdint.h>

#include "zgw/can.h"

/* Number of buses this instance serves (vcan0 .. vcanN-1). */
unsigned vcan_bus_count(void);

/* Put frames received from the network on bus `frames[i].bus`.
 * Thread-safe; wakes up every reader blocked on that bus. */
void vcan_inject_from_net(const struct zgw_can_frame *frames, size_t count);

/* Start the UDP ingress thread at the given SCHED_FIFO priority (0 = inherit). */
int vcan_udp_start(uint16_t port, int priority);

#endif /* DEVC_VCAN_H */
