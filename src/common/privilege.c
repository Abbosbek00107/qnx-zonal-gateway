/*
 * privilege.c - leave root for good (see zgw/privilege.h).
 *
 * QNX-specific APIs: procmgr_ability() with PROCMGR_ADN_ROOT/NONROOT domains,
 * PROCMGR_AOP_DENY/ALLOW/LOCK/SUBRANGE.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <grp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/pathmgr.h>
#include <sys/procmgr.h>

#include "zgw/privilege.h"

#define BOTH (PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT)
#define GONE (BOTH | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK)

static void die(const char *who, const char *what)
{
    fprintf(stderr, "%s: privilege drop failed at %s: %s - refusing to run\n", who, what,
            strerror(errno));
    exit(EXIT_FAILURE);
}

void zgw_drop_root(const char *who, uid_t uid)
{
    if (geteuid() != 0) {
        printf("%s: not started as root (uid %d), nothing to drop\n", who, (int)geteuid());
        return;
    }

    /* 1. What stays: SCHED_FIFO up to the ceiling, precise timers, and
     *    pulses to processes of another uid (CONNECTION: the heartbeat to the
     *    watchdog; plain MsgSend() needs no ability). Allowed
     *    for this process as non-root, and locked so it cannot widen. What
     *    goes: everything that touches the system rather than this process -
     *    path space, physical memory, I/O ports and interrupts, spawning,
     *    changing ids, other processes' memory and abilities, clock, reboot,
     *    tracing, mounting, security policy. Denied in BOTH domains and
     *    locked, so even a way back to uid 0 would not bring them back. */
    if (procmgr_ability(0,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK |
                PROCMGR_AID_PRIORITY, (uint64_t)1, (uint64_t)ZGW_PRIO_CEILING,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK |
                PROCMGR_AID_HIGH_RESOLUTION_TIMER,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK |
                PROCMGR_AID_CONNECTION,
            GONE | PROCMGR_AID_PATHSPACE,         GONE | PROCMGR_AID_REBOOT,
            GONE | PROCMGR_AID_CPUMODE,           GONE | PROCMGR_AID_RUNSTATE,
            GONE | PROCMGR_AID_RUNSTATE_BURST,    GONE | PROCMGR_AID_CONFSET,
            GONE | PROCMGR_AID_RSRCDBMGR,         GONE | PROCMGR_AID_MEM_ADD,
            GONE | PROCMGR_AID_MEM_PHYS,          GONE | PROCMGR_AID_MEM_SPECIAL,
            GONE | PROCMGR_AID_MEM_GLOBAL,        GONE | PROCMGR_AID_MEM_PEER,
            GONE | PROCMGR_AID_SPAWN,             GONE | PROCMGR_AID_FORK,
            GONE | PROCMGR_AID_SPAWN_SETUID,      GONE | PROCMGR_AID_SPAWN_SETGID,
            GONE | PROCMGR_AID_CHILD_NEWAPP,      GONE | PROCMGR_AID_INTERRUPT,
            GONE | PROCMGR_AID_IO,                GONE | PROCMGR_AID_TRACE,
            GONE | PROCMGR_AID_CLOCKSET,          GONE | PROCMGR_AID_SWAP,
            GONE | PROCMGR_AID_PATH_TRUST,        GONE | PROCMGR_AID_APS_ROOT,
            GONE | PROCMGR_AID_ABLE_CREATE,       GONE | PROCMGR_AID_ABLE_PRIV,
            GONE | PROCMGR_AID_XPROCESS_ABLE,     GONE | PROCMGR_AID_XPROCESS_DEBUG,
            GONE | PROCMGR_AID_XPROCESS_MEM_READ, GONE | PROCMGR_AID_CHROOT,
            GONE | PROCMGR_AID_POWER,             GONE | PROCMGR_AID_PROT_WRITE_AND_EXEC,
            GONE | PROCMGR_AID_HYP,               GONE | PROCMGR_AID_MAC_POLICY,
            GONE | PROCMGR_AID_SETTYPEID,         GONE | PROCMGR_AID_PRIVREG,
            GONE | PROCMGR_AID_MOUNTIFS,          GONE | PROCMGR_AID_CONTAINER_CREATE,
            GONE | PROCMGR_AID_CONTAINER_DESTROY, GONE | PROCMGR_AID_SETCONTAINERID,
            PROCMGR_AID_EOL) != EOK) {
        die(who, "procmgr_ability");
    }

    /* 2. Own identity: private group, no supplementary groups, and setuid()
     *    as root sets the real, effective AND saved uid. */
    gid_t gid = (gid_t)uid;
    if (setgroups(1, &gid) != 0) {
        die(who, "setgroups");
    }
    if (setgid(gid) != 0) {
        die(who, "setgid");
    }
    if (setuid(uid) != 0) {
        die(who, "setuid");
    }

    /* 3. The id-changing abilities were needed for step 2 only. */
    if (procmgr_ability(0, GONE | PROCMGR_AID_SETUID, GONE | PROCMGR_AID_SETGID,
                        PROCMGR_AID_EOL) != EOK) {
        die(who, "procmgr_ability(setuid)");
    }

    /* 4. Verify, fail closed. */
    errno = EPERM;
    if (getuid() != uid || geteuid() != uid || getegid() != gid) {
        die(who, "verify ids");
    }
    if (setuid(0) == 0) {
        errno = EPERM;
        die(who, "verify setuid(0) is refused");
    }
    /* Asking for a locked ability back is accepted but changes nothing, so
     * test the effect: claiming path space and I/O privilege must fail. */
    if (pathmgr_symlink("/proc", "/dev/zgw-privcheck") == 0) {
        unlink("/dev/zgw-privcheck");
        errno = EPERM;
        die(who, "verify path space is refused");
    }
    if (ThreadCtl(_NTO_TCTL_IO, 0) != -1) {
        errno = EPERM;
        die(who, "verify I/O privilege is refused");
    }

    printf("%s: dropped root -> uid %d gid %d; kept: priority 1..%d, hi-res timers, pulses; "
           "42 abilities denied+locked; verified setuid(0), path space, I/O refused\n",
           who, (int)uid, (int)gid, ZGW_PRIO_CEILING);
    fflush(stdout);
}
