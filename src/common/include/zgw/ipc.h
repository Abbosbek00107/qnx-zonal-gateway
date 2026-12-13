/*
 * ipc.h - QNX native message-passing protocol between ZGW processes.
 *
 * Every service registers a name with name_attach() and clients reach it with
 * name_open() + MsgSend().  MsgSend() is synchronous: the client blocks until
 * the server replies, and the server thread runs at the *client's* priority
 * while handling the request (QNX priority inheritance) - so a high-priority
 * IDS request is never stuck behind a low-priority telemetry poll.
 *
 *   service        name             messages
 *   zgw-gateway    "zgw-gateway"    GW_GET_STATS, GW_RESET_STATS, GW_QUARANTINE, GW_RELEASE
 *   zgw-ids        "zgw-ids"        IDS_GET_ALERTS, IDS_GET_STATS
 *   zgw-watchdog   "zgw-watchdog"   heartbeat pulses (ZGW_PULSE_HEARTBEAT, value = pid)
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_IPC_H
#define ZGW_IPC_H

#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>

#include "zgw/stats.h"
#include "zgw/routes.h"

#define ZGW_GATEWAY_NAME  "zgw-gateway"
#define ZGW_IDS_NAME      "zgw-ids"
#define ZGW_WATCHDOG_NAME "zgw-watchdog"

/* Pulse codes (user range starts at _PULSE_CODE_MINAVAIL). */
#define ZGW_PULSE_HEARTBEAT (_PULSE_CODE_MINAVAIL + 1)
#define ZGW_PULSE_TICK      (_PULSE_CODE_MINAVAIL + 2)

#define ZGW_HEARTBEAT_MS 100

/* Message types must stay above the range used by the system (_IO_MAX). */
enum zgw_msg_type {
    ZGW_MSG_GW_GET_STATS = _IO_MAX + 0x100,
    ZGW_MSG_GW_RESET_STATS,
    ZGW_MSG_GW_QUARANTINE,
    ZGW_MSG_GW_RELEASE,
    ZGW_MSG_IDS_GET_ALERTS,
    ZGW_MSG_IDS_GET_STATS,
    ZGW_MSG_IDS_REPORT, /* external sensor (zgw-hmi-bridge) reports a violation */
};

struct zgw_msg_hdr {
    uint16_t type;
    uint16_t subtype;
};

/* ---- Gateway --------------------------------------------------------------- */

#define ZGW_QUARANTINE_MAX 16

struct zgw_msg_quarantine { /* GW_QUARANTINE and GW_RELEASE */
    struct zgw_msg_hdr hdr;
    uint32_t id;          /* CAN id incl. ZGW_CAN_EFF_FLAG */
    uint32_t duration_ms; /* 0 = until released            */
    uint32_t reason;      /* enum zgw_alert_type           */
};

struct zgw_gw_stats {
    uint64_t uptime_ns;
    struct zgw_lat_stats lat[ZGW_DOMAIN_COUNT]; /* ingress -> forwarded */
    uint64_t rx[ZGW_VCAN_MAX_BUSES];
    uint64_t forwarded[ZGW_DOMAIN_COUNT];
    uint64_t dropped_unknown;
    uint64_t dropped_quarantine;
    uint64_t dropped_firewall;
    uint64_t queue_overflow;
    uint32_t queue_depth;
    uint32_t queue_max;
    int32_t prio[ZGW_DOMAIN_COUNT];
    uint32_t naive_mode;
    uint32_t last_firewall_id;
    uint32_t quarantine_count;
    uint32_t quarantine_id[ZGW_QUARANTINE_MAX];
    uint64_t req_forwarded; /* comfort -> chassis request routes passed  */
    uint64_t req_rejected;  /* ... refused: bad value or over rate limit */
};

/* ---- IDS ------------------------------------------------------------------- */

enum zgw_alert_type {
    ZGW_ALERT_UNKNOWN_ID = 1, /* id not in the routing table                 */
    ZGW_ALERT_RATE,           /* message arrives faster than its period      */
    ZGW_ALERT_E2E,            /* bad checksum or alive counter               */
    ZGW_ALERT_FLOOD,          /* bus load / high-priority id flood (DoS)     */
    ZGW_ALERT_TIMEOUT,        /* periodic message stopped (ECU silenced)     */
    ZGW_ALERT_FIREWALL,       /* comfort node used a safety-domain id        */
    ZGW_ALERT_HMI,            /* head unit (Android) sent a forbidden command */
    ZGW_ALERT_PLAUSIBILITY,   /* receiver rejected a signal that contradicts
                                 the vehicle state (e.g. crash while parked) */
};
#define ZGW_ALERT_LAST ZGW_ALERT_PLAUSIBILITY

enum zgw_alert_action {
    ZGW_ACTION_LOG = 0,
    ZGW_ACTION_QUARANTINE = 1, /* gateway stops forwarding the id */
};

struct zgw_alert {
    uint64_t seq;
    uint64_t ts_ns;
    uint32_t id;
    uint8_t bus;
    uint8_t type;   /* enum zgw_alert_type   */
    uint8_t action; /* enum zgw_alert_action */
    uint8_t reserved;
    uint32_t count; /* events aggregated into this alert */
    char text[44];
};

#define ZGW_ALERTS_PER_REPLY 16

struct zgw_msg_get_alerts {
    struct zgw_msg_hdr hdr;
    uint64_t since_seq; /* return alerts with seq > since_seq */
};

struct zgw_msg_ids_report { /* IDS_REPORT: raise an alert on behalf of a sensor */
    struct zgw_msg_hdr hdr;
    uint32_t type; /* enum zgw_alert_type  */
    uint32_t id;   /* CAN id concerned, or 0 */
    uint32_t bus;
    char text[44];
};

struct zgw_alerts_reply {
    uint32_t count;
    uint32_t reserved;
    uint64_t latest_seq;
    struct zgw_alert alert[ZGW_ALERTS_PER_REPLY];
};

struct zgw_ids_stats {
    uint64_t frames_inspected;
    uint64_t alerts_total;
    uint64_t alerts_by_type[12]; /* index = enum zgw_alert_type, room to grow */
    uint32_t bus_load_fps[ZGW_VCAN_MAX_BUSES]; /* frames per second, last window */
    uint32_t learning;                          /* 1 while learning baseline     */
    uint32_t reserved;
};

static inline const char *zgw_alert_name(unsigned t)
{
    static const char *const names[] = {"?",     "UNKNOWN_ID", "RATE",    "E2E",
                                        "FLOOD", "TIMEOUT",    "FIREWALL", "HMI",
                                        "PLAUSIBILITY"};
    return t < sizeof(names) / sizeof(names[0]) ? names[t] : "?";
}

/* ---- Helpers (src/common/ipc.c) -------------------------------------------- */

/* Heartbeat client for the watchdog.  Connects lazily, survives restarts. */
struct zgw_heartbeat {
    int coid;
    uint64_t next_retry_ns;
};
void zgw_heartbeat_init(struct zgw_heartbeat *hb);
void zgw_heartbeat_beat(struct zgw_heartbeat *hb);

/* Self-connection + periodic timer that delivers ZGW_PULSE_TICK to `chid`. */
int zgw_start_tick_timer(int chid, unsigned period_ms, int pulse_prio);

/* Synchronous request: connect (cached in *coid), MsgSend, reconnect on failure.
 * Fails with ETIMEDOUT if the server does not answer within this time. */
#define ZGW_REQUEST_TIMEOUT_MS 100
int zgw_request(int *coid, const char *name, const void *req, size_t req_len, void *reply,
                size_t reply_len);

/* Effective uid of the process that sent message `rcvid` (asked from the kernel,
 * not taken from the message), or (uid_t)-1. Pid in *pid if not NULL. */
uid_t zgw_sender(int rcvid, pid_t *pid);

#endif /* ZGW_IPC_H */
