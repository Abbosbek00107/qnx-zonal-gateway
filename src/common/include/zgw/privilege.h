/*
 * privilege.h - least privilege for the ZGW services (src/common/privilege.c).
 *
 * Every service is started as root by zgw-watchdog, because a few start-up
 * steps need it: attaching a path name (devc-vcan), registering a name
 * (name_attach), opening a CAN bus. Once those are done the service calls
 * zgw_drop_root(), which, in this order:
 *
 *   1. procmgr_ability(): keeps only the abilities the service still needs as
 *      a non-root process (SCHED_FIFO priorities up to 63, high-resolution
 *      timers, pulses to other users' processes = heartbeats), denies 42 system-level abilities (path space, physical
 *      memory, I/O ports, interrupts, spawn, setuid, reboot, clock, tracing,
 *      other processes' memory, ...) in both the root and non-root domain
 *      and LOCKS them, so they cannot be given back later;
 *   2. setgroups() / setgid() / setuid() to the service's own identity below
 *      (real, effective and saved ids, so there is no way back to uid 0);
 *   3. checks the result and exits if anything is off (fail closed):
 *      uid must not be 0, and setuid(0), claiming path space and I/O
 *      privilege must all be refused.
 *
 * Which bus a service may open is decided by devc-vcan from the client's uid
 * (config/vcan.acl), so the identities are also the access-control subjects.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_PRIVILEGE_H
#define ZGW_PRIVILEGE_H

#include <sys/types.h>

/* One uid (and a private group with the same number) per service. These ids
 * need no /etc/passwd entry: QNX accepts numeric credentials as they are. */
#define ZGW_UID_VCAN      620 /* devc-vcan      */
#define ZGW_UID_GATEWAY   621 /* zgw-gateway    */
#define ZGW_UID_IDS       622 /* zgw-ids        */
#define ZGW_UID_COMFORT   623 /* zgw-comfort    */
#define ZGW_UID_CLUSTER   624 /* zgw-cluster    */
#define ZGW_UID_TELEMETRY 625 /* zgw-telemetry  */
#define ZGW_UID_HMI       626 /* zgw-hmi-bridge */

/* Highest SCHED_FIFO priority a dropped service may still request. */
#define ZGW_PRIO_CEILING 63

/* Leave root for good as `uid` (see above). `who` prefixes the log line.
 * Does nothing if the process is not root to begin with. Never returns on
 * failure: the process exits, because running with more rights than planned
 * is worse than not running (the watchdog reports the failure). */
void zgw_drop_root(const char *who, uid_t uid);

#endif /* ZGW_PRIVILEGE_H */
