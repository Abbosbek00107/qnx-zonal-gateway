/*
 * ipc.c - helpers for QNX message passing between ZGW processes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "zgw/ipc.h"
#include "zgw/zgw.h"

void zgw_heartbeat_init(struct zgw_heartbeat *hb)
{
    hb->coid = -1;
    hb->next_retry_ns = 0;
}

void zgw_heartbeat_beat(struct zgw_heartbeat *hb)
{
    uint64_t now = zgw_now_ns();
    if (hb->coid == -1) {
        if (now < hb->next_retry_ns) {
            return;
        }
        /* name_open() finds the watchdog's channel via /dev/name/local. */
        hb->coid = name_open(ZGW_WATCHDOG_NAME, 0);
        if (hb->coid == -1) {
            hb->next_retry_ns = now + ZGW_NS_PER_SEC; /* not running: try again later */
            return;
        }
    }
    /* A pulse is a tiny non-blocking message: the sender never waits. */
    if (MsgSendPulse(hb->coid, -1, ZGW_PULSE_HEARTBEAT, getpid()) == -1) {
        name_close(hb->coid); /* watchdog restarted - reconnect next time */
        hb->coid = -1;
    }
}

int zgw_start_tick_timer(int chid, unsigned period_ms, int pulse_prio)
{
    /* Connect to our own channel so the kernel timer can send pulses to it. */
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return -1;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, pulse_prio, ZGW_PULSE_TICK, 0);

    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        return -1;
    }
    struct itimerspec its;
    its.it_value = zgw_ns_to_timespec((uint64_t)period_ms * ZGW_NS_PER_MS);
    its.it_interval = its.it_value;
    return timer_settime(timer, 0, &its, NULL);
}

int zgw_request(int *coid, const char *name, const void *req, size_t req_len, void *reply,
                size_t reply_len)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (*coid == -1) {
            *coid = name_open(name, 0);
            if (*coid == -1) {
                return -1;
            }
        }
        /* Never wait for a hung server: a stopped gateway must not stall the
         * cluster, the IDS or the bridge until the watchdog kills them too.
         * The kernel unblocks us after ZGW_REQUEST_TIMEOUT_MS. */
        uint64_t limit = (uint64_t)ZGW_REQUEST_TIMEOUT_MS * ZGW_NS_PER_MS;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &limit, NULL);
        if (MsgSend(*coid, req, req_len, reply, reply_len) != -1) {
            return 0;
        }
        int err = errno;
        if (err == ETIMEDOUT) {
            return -1; /* keep the connection: re-opening would also wait for the server */
        }
        name_close(*coid); /* server gone (restarted?) - reconnect once */
        *coid = -1;
        errno = err;
        if (err != EBADF && err != ESRCH && err != ENOTCONN) {
            return -1;
        }
    }
    return -1;
}

uid_t zgw_sender(int rcvid, pid_t *pid)
{
    struct _msg_info mi;
    struct _client_info ci;
    if (MsgInfo(rcvid, &mi) == -1 || ConnectClientInfo(mi.scoid, &ci, 0) == -1) {
        return (uid_t)-1;
    }
    if (pid != NULL) {
        *pid = ci.pid;
    }
    return ci.cred.euid;
}
