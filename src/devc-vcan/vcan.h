/*
 * vcan.h - internal interface between the parts of devc-vcan.
 *
 *   main.c      resource manager: /dev/vcanN, rings, blocking reads, devctl
 *   udp_feed.c  network ingress: host replay/attack tools -> bus
 *   acl.c       who may open which bus (config/vcan.acl)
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
int vcan_udp_start(uint16_t port, int priority, const char *source);

/* Per-bus access control (acl.c, config/vcan.acl). */
#include <sys/types.h>
#define VCAN_ACL_READ  0x1u /* same bits as _IO_FLAG_RD / _IO_FLAG_WR */
#define VCAN_ACL_WRITE 0x2u
/* the development host on the libvirt network: the only "other ECUs" on the wire */
#define VCAN_UDP_SENDER  "192.168.122.1"
#define VCAN_ACL_DEFAULT "/data/zgw/etc/vcan.acl"

/* Load the table; returns the number of entries or -1. */
int vcan_acl_load(const char *path);

/* VCAN_ACL_READ|WRITE bits `uid` holds on `bus` (root: both, unknown: 0). */
unsigned vcan_acl_rights(unsigned bus, uid_t uid);

/* Service name for log lines. */
const char *vcan_acl_who(uid_t uid);

#endif /* DEVC_VCAN_H */
