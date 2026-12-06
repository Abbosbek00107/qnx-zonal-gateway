/*
 * zgw-ctl - command-line client for the ZGW services (QNX message passing).
 *
 *   zgw-ctl stats                 gateway latency + counters
 *   zgw-ctl reset                 clear gateway statistics
 *   zgw-ctl quarantine 0x100 5000 stop forwarding id 0x100 for 5 s
 *   zgw-ctl release [0x100]       lift one / all quarantines
 *   zgw-ctl alerts                IDS alerts
 *   zgw-ctl ids                   IDS statistics
 *   zgw-ctl services              watchdog: service states and restarts
 *
 * Each command is one MsgSend() to a name registered with name_attach().
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>

#include "zgw/ipc.h"
#include "zgw/watchdog.h"
#include "zgw/zgw.h"

static int gw_coid = -1;
static int ids_coid = -1;

static int request(int *coid, const char *name, const void *req, size_t len, void *reply,
                   size_t rlen)
{
    if (zgw_request(coid, name, req, len, reply, rlen) != 0) {
        fprintf(stderr, "%s: %s (is it running?)\n", name, strerror(errno));
        return -1;
    }
    return 0;
}

static int cmd_stats(void)
{
    struct zgw_msg_hdr req = {.type = ZGW_MSG_GW_GET_STATS};
    struct zgw_gw_stats st;
    if (request(&gw_coid, ZGW_GATEWAY_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        return EXIT_FAILURE;
    }
    printf("gateway: %s, uptime %.1f s, rx chassis %llu comfort %llu\n",
           st.naive_mode ? "NAIVE" : "prioritised", (double)st.uptime_ns / 1e9,
           (unsigned long long)st.rx[0], (unsigned long long)st.rx[1]);
    printf("  domain   prio  forwarded   avg us  p99 us   max us  deadline  misses\n");
    for (int d = 0; d < ZGW_DOMAIN_COUNT; d++) {
        const struct zgw_lat_stats *l = &st.lat[d];
        printf("  %-7s  %4d  %9llu  %7llu  <%6llu  %7llu  %5llu us  %llu\n",
               zgw_domain_name((unsigned)d), st.prio[d], (unsigned long long)st.forwarded[d],
               (unsigned long long)(l->count ? l->sum_ns / l->count / 1000 : 0),
               (unsigned long long)zgw_lat_percentile_us(l, 99),
               (unsigned long long)(l->max_ns / 1000),
               (unsigned long long)(l->deadline_ns / 1000),
               (unsigned long long)l->deadline_miss);
    }
    printf("  drops: unknown %llu  quarantine %llu  firewall %llu (last 0x%X)  queue %llu"
           "  [depth %u/%u]\n",
           (unsigned long long)st.dropped_unknown, (unsigned long long)st.dropped_quarantine,
           (unsigned long long)st.dropped_firewall, st.last_firewall_id & ZGW_CAN_EFF_MASK,
           (unsigned long long)st.queue_overflow, st.queue_depth, st.queue_max);
    printf("  request routes (comfort -> chassis): forwarded %llu  rejected %llu\n",
           (unsigned long long)st.req_forwarded, (unsigned long long)st.req_rejected);
    printf("  quarantined:");
    for (unsigned i = 0; i < st.quarantine_count; i++) {
        printf(" 0x%X", st.quarantine_id[i] & ZGW_CAN_EFF_MASK);
    }
    printf("%s\n", st.quarantine_count ? "" : " none");
    return EXIT_SUCCESS;
}

static uint32_t parse_id(const char *s)
{
    unsigned long id = strtoul(s, NULL, 16);
    return id > ZGW_CAN_SFF_MASK ? ((uint32_t)id | ZGW_CAN_EFF_FLAG) : (uint32_t)id;
}

static int cmd_alerts(void)
{
    struct zgw_msg_get_alerts req = {.hdr.type = ZGW_MSG_IDS_GET_ALERTS, .since_seq = 0};
    struct zgw_alerts_reply rep;
    int total = 0;
    do {
        if (request(&ids_coid, ZGW_IDS_NAME, &req, sizeof(req), &rep, sizeof(rep)) != 0) {
            return EXIT_FAILURE;
        }
        for (unsigned i = 0; i < rep.count; i++) {
            const struct zgw_alert *a = &rep.alert[i];
            printf("#%-4llu %9.3f s  vcan%u  %-10s id 0x%03X  x%-5u %s%s\n",
                   (unsigned long long)a->seq, (double)a->ts_ns / 1e9, a->bus,
                   zgw_alert_name(a->type), a->id & ZGW_CAN_EFF_MASK, a->count, a->text,
                   a->action == ZGW_ACTION_QUARANTINE ? "  -> QUARANTINED" : "");
            req.since_seq = a->seq;
            total++;
        }
    } while (rep.count == ZGW_ALERTS_PER_REPLY);
    if (total == 0) {
        printf("no alerts\n");
    }
    return EXIT_SUCCESS;
}

static int cmd_ids(void)
{
    struct zgw_msg_hdr req = {.type = ZGW_MSG_IDS_GET_STATS};
    struct zgw_ids_stats st;
    if (request(&ids_coid, ZGW_IDS_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        return EXIT_FAILURE;
    }
    printf("ids: %s, inspected %llu frames, %llu alerts\n",
           st.learning ? "LEARNING" : "detecting", (unsigned long long)st.frames_inspected,
           (unsigned long long)st.alerts_total);
    printf("  bus load: chassis %u fps, comfort %u fps\n", st.bus_load_fps[0],
           st.bus_load_fps[1]);
    for (unsigned t = ZGW_ALERT_UNKNOWN_ID; t <= ZGW_ALERT_LAST; t++) {
        printf("  %-10s %llu\n", zgw_alert_name(t), (unsigned long long)st.alerts_by_type[t]);
    }
    return EXIT_SUCCESS;
}

static int cmd_services(void)
{
    static int wd_coid = -1;
    struct zgw_msg_hdr req = {.type = ZGW_MSG_WD_GET_STATUS};
    struct zgw_wd_status st;
    if (request(&wd_coid, ZGW_WATCHDOG_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        return EXIT_FAILURE;
    }
    printf("  service          pid       state     restarts  last heartbeat\n");
    for (unsigned i = 0; i < st.count; i++) {
        const struct zgw_wd_service *s = &st.service[i];
        printf("  %-15s %8d  %-9s %8u  ", s->name, s->pid, zgw_wd_state_name(s->state),
               s->restarts);
        if (s->last_beat_ms || s->state == ZGW_WD_RUNNING) {
            printf("%u ms ago\n", s->last_beat_ms);
        } else {
            printf("-\n");
        }
    }
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "stats";

    if (strcmp(cmd, "services") == 0) {
        return cmd_services();
    }
    if (strcmp(cmd, "stats") == 0) {
        return cmd_stats();
    }
    if (strcmp(cmd, "reset") == 0) {
        struct zgw_msg_hdr req = {.type = ZGW_MSG_GW_RESET_STATS};
        return request(&gw_coid, ZGW_GATEWAY_NAME, &req, sizeof(req), NULL, 0) ? 1 : 0;
    }
    if (strcmp(cmd, "quarantine") == 0 && argc >= 3) {
        struct zgw_msg_quarantine req = {.hdr.type = ZGW_MSG_GW_QUARANTINE,
                                         .id = parse_id(argv[2]),
                                         .duration_ms = argc > 3 ? (uint32_t)atoi(argv[3]) : 0};
        return request(&gw_coid, ZGW_GATEWAY_NAME, &req, sizeof(req), NULL, 0) ? 1 : 0;
    }
    if (strcmp(cmd, "release") == 0) {
        struct zgw_msg_quarantine req = {.hdr.type = ZGW_MSG_GW_RELEASE,
                                         .id = argc > 2 ? parse_id(argv[2]) : 0};
        return request(&gw_coid, ZGW_GATEWAY_NAME, &req, sizeof(req), NULL, 0) ? 1 : 0;
    }
    if (strcmp(cmd, "alerts") == 0) {
        return cmd_alerts();
    }
    if (strcmp(cmd, "ids") == 0) {
        return cmd_ids();
    }
    fprintf(stderr, "usage: %s stats|reset|quarantine ID [ms]|release [ID]|alerts|ids|services\n",
            argv[0]);
    return EXIT_FAILURE;
}
