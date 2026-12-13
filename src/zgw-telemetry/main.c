/*
 * zgw-telemetry - publishes the gateway's state to the host dashboard.
 *
 * Every interval (default 100 ms, timer pulse) it collects
 *   - the latest frame of every id on vcan0..2 (reader threads),
 *   - gateway statistics            MsgSend -> "zgw-gateway"
 *   - IDS statistics + new alerts   MsgSend -> "zgw-ids"
 *   - service status                MsgSend -> "zgw-watchdog"
 * and sends one JSON datagram to the host (default 192.168.122.1:29537).
 *
 * It runs at a LOW priority on purpose: under overload the dashboard may lag,
 * the safety path never does.  Decoding signals is left to the host (DBC).
 *
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <devctl.h>
#include <sys/neutrino.h>

#include "zgw/privilege.h"
#include "zgw/can.h"
#include "zgw/ipc.h"
#include "zgw/util.h"
#include "zgw/watchdog.h"
#include "zgw/zgw.h"

#define TELEMETRY_PORT 29537
#define IDS_PER_BUS    64
#define BUSES          3

struct last_frame {
    struct zgw_can_frame f;
    uint32_t count;
};

static struct {
    pthread_mutex_t lock;
    struct last_frame frames[BUSES][IDS_PER_BUS];
    unsigned nframes[BUSES];
} cache = {.lock = PTHREAD_MUTEX_INITIALIZER};

/* ---- tiny JSON writer ------------------------------------------------------- */

struct jbuf {
    char buf[16384];
    size_t len;
};

static void jb(struct jbuf *j, const char *fmt, ...)
{
    if (j->len >= sizeof(j->buf)) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(j->buf + j->len, sizeof(j->buf) - j->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        /* truncated: mark the buffer full; the datagram is then not sent */
        j->len = (size_t)n < sizeof(j->buf) - j->len ? j->len + (size_t)n : sizeof(j->buf);
    }
}

static void jb_trim_comma(struct jbuf *j)
{
    if (j->len > 0 && j->buf[j->len - 1] == ',') {
        j->len--;
    }
}

static void jb_string(struct jbuf *j, const char *s)
{
    jb(j, "\"");
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') {
            jb(j, "\\%c", *s);
        } else if ((unsigned char)*s >= 0x20) {
            jb(j, "%c", *s);
        }
    }
    jb(j, "\"");
}

/* ---- bus readers ------------------------------------------------------------ */

static void *rx_thread(void *arg)
{
    unsigned bus = (unsigned)(uintptr_t)arg;
    char name[16];
    snprintf(name, sizeof(name), "rx-vcan%u", bus);
    zgw_name_thread(name);
    int fd = zgw_vcan_open(bus, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "telemetry: vcan%u: %s\n", bus, strerror(errno));
        exit(EXIT_FAILURE);
    }
    struct zgw_can_frame frames[64];
    for (;;) {
        ssize_t n = read(fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            exit(EXIT_FAILURE);
        }
        pthread_mutex_lock(&cache.lock);
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            struct last_frame *lf = cache.frames[bus];
            unsigned k;
            for (k = 0; k < cache.nframes[bus] && lf[k].f.id != frames[i].id; k++) {
            }
            if (k == cache.nframes[bus]) {
                if (k == IDS_PER_BUS) {
                    continue; /* table full (flood of random ids) */
                }
                cache.nframes[bus]++;
                lf[k].count = 0;
            }
            lf[k].f = frames[i];
            lf[k].count++;
        }
        pthread_mutex_unlock(&cache.lock);
    }
    return NULL;
}

/* ---- snapshot ------------------------------------------------------------- */

static int gw_coid = -1, ids_coid = -1, wd_coid = -1;
static uint64_t alert_seq;

static void add_lat(struct jbuf *j, const char *name, const struct zgw_lat_stats *l,
                    uint64_t fwd, int prio)
{
    jb(j, "\"%s\":{\"prio\":%d,\"fwd\":%llu,\"sum_us\":%llu,\"avg_us\":%llu,\"p99_us\":%llu,\"max_us\":%llu,"
          "\"deadline_us\":%llu,\"miss\":%llu,\"hist\":[",
       name, prio, (unsigned long long)fwd, (unsigned long long)(l->sum_ns / 1000),
       (unsigned long long)(l->count ? l->sum_ns / l->count / 1000 : 0),
       (unsigned long long)zgw_lat_percentile_us(l, 99), (unsigned long long)(l->max_ns / 1000),
       (unsigned long long)(l->deadline_ns / 1000), (unsigned long long)l->deadline_miss);
    for (int b = 0; b < ZGW_LAT_BUCKETS; b++) {
        jb(j, "%u,", l->hist[b]);
    }
    jb_trim_comma(j);
    jb(j, "]},");
}

static void add_gateway(struct jbuf *j)
{
    struct zgw_msg_hdr req = {.type = ZGW_MSG_GW_GET_STATS};
    struct zgw_gw_stats st;
    if (zgw_request(&gw_coid, ZGW_GATEWAY_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        jb(j, "\"gw\":null,");
        return;
    }
    jb(j, "\"gw\":{\"naive\":%u,\"uptime\":%.1f,", st.naive_mode, (double)st.uptime_ns / 1e9);
    add_lat(j, "safety", &st.lat[0], st.forwarded[0], st.prio[0]);
    add_lat(j, "comfort", &st.lat[1], st.forwarded[1], st.prio[1]);
    jb(j, "\"rx\":[%llu,%llu],\"drop_unknown\":%llu,\"drop_quarantine\":%llu,"
          "\"drop_firewall\":%llu,\"queue_overflow\":%llu,\"queue\":%u,\"quarantined\":[",
       (unsigned long long)st.rx[0], (unsigned long long)st.rx[1],
       (unsigned long long)st.dropped_unknown, (unsigned long long)st.dropped_quarantine,
       (unsigned long long)st.dropped_firewall, (unsigned long long)st.queue_overflow,
       st.queue_depth);
    for (unsigned i = 0; i < st.quarantine_count; i++) {
        jb(j, "%u,", st.quarantine_id[i] & ZGW_CAN_EFF_MASK);
    }
    jb_trim_comma(j);
    jb(j, "]},");
}

static void add_ids(struct jbuf *j)
{
    struct zgw_msg_hdr req = {.type = ZGW_MSG_IDS_GET_STATS};
    struct zgw_ids_stats st;
    if (zgw_request(&ids_coid, ZGW_IDS_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        jb(j, "\"ids\":null,\"alerts\":[],");
        return;
    }
    jb(j, "\"ids\":{\"learning\":%u,\"inspected\":%llu,\"alerts\":%llu,\"load\":[%u,%u],"
          "\"by_type\":{",
       st.learning, (unsigned long long)st.frames_inspected,
       (unsigned long long)st.alerts_total, st.bus_load_fps[0], st.bus_load_fps[1]);
    for (unsigned t = ZGW_ALERT_UNKNOWN_ID; t <= ZGW_ALERT_LAST; t++) {
        jb(j, "\"%s\":%llu,", zgw_alert_name(t), (unsigned long long)st.alerts_by_type[t]);
    }
    jb_trim_comma(j);
    jb(j, "}},\"alerts\":[");

    struct zgw_msg_get_alerts areq = {.hdr.type = ZGW_MSG_IDS_GET_ALERTS, .since_seq = alert_seq};
    struct zgw_alerts_reply rep;
    if (zgw_request(&ids_coid, ZGW_IDS_NAME, &areq, sizeof(areq), &rep, sizeof(rep)) == 0) {
        if (rep.latest_seq < alert_seq) { /* IDS restarted: sequence numbers reset */
            alert_seq = 0;
        }
        for (unsigned i = 0; i < rep.count; i++) {
            const struct zgw_alert *a = &rep.alert[i];
            jb(j, "{\"seq\":%llu,\"bus\":%u,\"type\":\"%s\",\"id\":%u,\"count\":%u,\"q\":%u,\"text\":",
               (unsigned long long)a->seq, a->bus, zgw_alert_name(a->type),
               a->id & ZGW_CAN_EFF_MASK, a->count, a->action == ZGW_ACTION_QUARANTINE);
            jb_string(j, a->text);
            jb(j, "},");
            alert_seq = a->seq;
        }
    }
    jb_trim_comma(j);
    jb(j, "],");
}

static void add_services(struct jbuf *j)
{
    struct zgw_msg_hdr req = {.type = ZGW_MSG_WD_GET_STATUS};
    struct zgw_wd_status st;
    if (zgw_request(&wd_coid, ZGW_WATCHDOG_NAME, &req, sizeof(req), &st, sizeof(st)) != 0) {
        jb(j, "\"services\":null,");
        return;
    }
    jb(j, "\"services\":[");
    for (unsigned i = 0; i < st.count; i++) {
        const struct zgw_wd_service *s = &st.service[i];
        jb(j, "{\"name\":");
        jb_string(j, s->name);
        jb(j, ",\"pid\":%d,\"state\":\"%s\",\"restarts\":%u,\"beat_ms\":%u},", s->pid,
           zgw_wd_state_name(s->state), s->restarts, s->last_beat_ms);
    }
    jb_trim_comma(j);
    jb(j, "],");
}

static void add_frames(struct jbuf *j)
{
    jb(j, "\"frames\":[");
    pthread_mutex_lock(&cache.lock);
    for (unsigned bus = 0; bus < BUSES; bus++) {
        for (unsigned k = 0; k < cache.nframes[bus]; k++) {
            const struct last_frame *lf = &cache.frames[bus][k];
            jb(j, "[%u,%u,\"", bus, zgw_can_id(&lf->f));
            for (unsigned b = 0; b < lf->f.dlc; b++) {
                jb(j, "%02x", lf->f.data[b]);
            }
            jb(j, "\",%u],", lf->count);
        }
    }
    pthread_mutex_unlock(&cache.lock);
    jb_trim_comma(j);
    jb(j, "],");
}

static void add_buses(struct jbuf *j)
{
    jb(j, "\"buses\":[");
    for (unsigned bus = 0; bus < BUSES; bus++) {
        int fd = zgw_vcan_open(bus, O_RDONLY);
        struct zgw_vcan_stats st;
        if (fd != -1 && devctl(fd, ZGW_DCMD_VCAN_GET_STATS, &st, sizeof(st), NULL) == EOK) {
            jb(j, "{\"frames\":%llu,\"net\":%llu,\"overruns\":%llu,\"readers\":%u},",
               (unsigned long long)st.frames_total, (unsigned long long)st.frames_from_net,
               (unsigned long long)st.overruns, st.readers - 1);
        } else {
            jb(j, "null,");
        }
        if (fd != -1) {
            close(fd);
        }
    }
    jb_trim_comma(j);
    jb(j, "]");
}

int main(int argc, char **argv)
{
    const char *host = "192.168.122.1";
    int port = TELEMETRY_PORT;
    unsigned interval = 100;
    int prio = 10;
    int opt;
    while ((opt = getopt(argc, argv, "H:P:i:p:h")) != -1) {
        switch (opt) {
        case 'H': host = optarg; break;
        case 'P': port = atoi(optarg); break;
        case 'i': interval = (unsigned)atoi(optarg); break;
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-H host] [-P port] [-i interval_ms] [-p prio]\n", argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    zgw_set_fifo_priority(prio);

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in dst = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (sock == -1 || inet_pton(AF_INET, host, &dst.sin_addr) != 1) {
        fprintf(stderr, "telemetry: bad host %s\n", host);
        return EXIT_FAILURE;
    }

    for (unsigned bus = 0; bus < BUSES; bus++) {
        pthread_t tid;
        pthread_create(&tid, NULL, rx_thread, (void *)(uintptr_t)bus);
    }
    int chid = ChannelCreate(0);
    if (chid == -1 || zgw_start_tick_timer(chid, interval, prio) != 0) {
        perror("telemetry: timer");
        return EXIT_FAILURE;
    }
    printf("zgw-telemetry %s: -> %s:%d every %u ms (prio %d)\n", ZGW_VERSION, host, port,
           interval, prio);
    fflush(stdout);

    struct zgw_heartbeat hb;
    zgw_heartbeat_init(&hb);
    static struct jbuf j;
    uint64_t start = zgw_now_ns();
    struct _pulse pulse;
    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-telemetry", ZGW_UID_TELEMETRY);

    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1 ||
            pulse.code != ZGW_PULSE_TICK) {
            continue;
        }
        zgw_heartbeat_beat(&hb);
        j.len = 0;
        jb(&j, "{\"t\":%.2f,", (double)(zgw_now_ns() - start) / 1e9);
        add_gateway(&j);
        add_ids(&j);
        add_services(&j);
        add_frames(&j);
        add_buses(&j);
        jb(&j, "}");
        if (j.len < sizeof(j.buf)) { /* never a truncated, invalid JSON document */
            sendto(sock, j.buf, j.len, 0, (struct sockaddr *)&dst, sizeof(dst));
        }
    }
}
