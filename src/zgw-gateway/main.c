/*
 * zgw-gateway - real-time zonal gateway core.
 *
 * Routes CAN traffic between the zonal buses according to config/routes.conf:
 *
 *   vcan0 chassis ──► rx-chassis (FIFO 60) ──safety──►  vcan2 rear zone   (immediately)
 *                                          └─comfort─► queue ─► fwd-comfort (FIFO 25) ─► vcan1
 *   vcan1 comfort ──► rx-comfort (FIFO 25)  firewall: comfort nodes may not use
 *                                           safety-domain ids.  The only frames that
 *                                           cross from comfort to chassis are explicit
 *                                           request routes (src 1, dst 0 in routes.conf,
 *                                           e.g. the head unit's drive-mode request),
 *                                           each value- and rate-checked here.
 *
 * Mixed criticality on one CPU complex: the safety path runs at a priority no
 * comfort or infotainment work can pre-empt, so a CPU-hungry low-priority load
 * delays comfort frames but never brake frames.  Run with -N ("naive") to put
 * everything in one thread at the default priority and compare.
 *
 * Control interface (QNX message passing, name "zgw-gateway"):
 *   GW_GET_STATS / GW_RESET_STATS   latency + counters for the dashboard
 *   GW_QUARANTINE / GW_RELEASE      IDS asks the gateway to stop forwarding an id
 * A periodic timer pulse drives the watchdog heartbeat and quarantine expiry.
 *
 * QNX-specific APIs: name_attach(), MsgReceive(), MsgReply(), MsgError(),
 *   pulses, timer_create(SIGEV_PULSE), SCHED_FIFO threads, pthread_setname_np(),
 *   priority-inheriting mutexes (QNX default).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "zgw/privilege.h"
#include "zgw/can.h"
#include "zgw/ipc.h"
#include "zgw/routes.h"
#include "zgw/stats.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

#define QUEUE_SIZE 1024 /* comfort forwarding queue, frames */

struct quarantine {
    uint32_t id;
    uint64_t until_ns; /* 0 = until released */
};

static struct {
    struct zgw_routes routes;
    int prio[ZGW_DOMAIN_COUNT];
    int naive;
    int verbose;
    uint64_t start_ns;

    int fd_in[ZGW_VCAN_MAX_BUSES];  /* per-thread read fds                */
    int fd_out[ZGW_VCAN_MAX_BUSES]; /* safety path writes vcan2           */
    int fd_comfort_out;             /* comfort worker writes vcan1        */
    int fd_req_out;                 /* request routes write vcan0         */
    double req_tokens;              /* request-route rate limiter         */
    uint64_t req_tokens_ts;

    pthread_mutex_t stats_lock;
    struct zgw_gw_stats stats;

    pthread_mutex_t q_lock;
    struct quarantine quarantine[ZGW_QUARANTINE_MAX];
    unsigned quarantine_count;

    /* comfort queue: rx-chassis -> fwd-comfort */
    pthread_mutex_t cq_lock;
    pthread_cond_t cq_cond;
    struct zgw_can_frame cq[QUEUE_SIZE];
    unsigned cq_head, cq_tail;
} gw = {
    .prio = {60, 25},
    .stats_lock = PTHREAD_MUTEX_INITIALIZER,
    .q_lock = PTHREAD_MUTEX_INITIALIZER,
    .cq_lock = PTHREAD_MUTEX_INITIALIZER,
    .cq_cond = PTHREAD_COND_INITIALIZER,
};

static uint64_t deadline_ns[ZGW_DOMAIN_COUNT] = {1 * ZGW_NS_PER_MS, 10 * ZGW_NS_PER_MS};

/* ===========================================================================
 *  Forwarding paths
 * =========================================================================== */

static int is_quarantined(uint32_t id)
{
    int hit = 0;
    pthread_mutex_lock(&gw.q_lock);
    for (unsigned i = 0; i < gw.quarantine_count; i++) {
        if (gw.quarantine[i].id == id) {
            hit = 1;
            break;
        }
    }
    pthread_mutex_unlock(&gw.q_lock);
    return hit;
}

static void count(uint64_t *counter)
{
    pthread_mutex_lock(&gw.stats_lock);
    (*counter)++;
    pthread_mutex_unlock(&gw.stats_lock);
}

static void forward(int fd, const struct zgw_can_frame *f, enum zgw_domain domain)
{
    if (write(fd, f, sizeof(*f)) != (ssize_t)sizeof(*f)) {
        perror("gateway: write");
        return;
    }
    uint64_t latency = zgw_now_ns() - f->ts_ns;
    pthread_mutex_lock(&gw.stats_lock);
    gw.stats.forwarded[domain]++;
    zgw_lat_add(&gw.stats.lat[domain], latency);
    pthread_mutex_unlock(&gw.stats_lock);
}

static void comfort_enqueue(const struct zgw_can_frame *f)
{
    pthread_mutex_lock(&gw.cq_lock);
    unsigned depth = gw.cq_head - gw.cq_tail;
    if (depth >= QUEUE_SIZE) {
        pthread_mutex_unlock(&gw.cq_lock);
        count(&gw.stats.queue_overflow);
        return;
    }
    gw.cq[gw.cq_head++ % QUEUE_SIZE] = *f;
    pthread_cond_signal(&gw.cq_cond);
    pthread_mutex_unlock(&gw.cq_lock);
}

/* Decide what happens to one frame from the chassis bus. */
static void route_chassis_frame(const struct zgw_can_frame *f)
{
    const struct zgw_route *r = zgw_routes_find(&gw.routes, f->id);
    if (r != NULL && r->src == ZGW_BUS_COMFORT && r->dst == ZGW_BUS_CHASSIS) {
        return; /* a request this gateway itself forwarded from the comfort bus */
    }
    if (r == NULL || r->src != ZGW_BUS_CHASSIS) {
        count(&gw.stats.dropped_unknown); /* the IDS reports it */
        return;
    }
    if (r->dst == ZGW_ROUTE_LOCAL) {
        return;
    }
    if (is_quarantined(f->id)) {
        count(&gw.stats.dropped_quarantine);
        return;
    }
    if (r->domain == ZGW_DOMAIN_SAFETY) {
        forward(gw.fd_out[r->dst], f, ZGW_DOMAIN_SAFETY);
    } else if (gw.naive) {
        forward(gw.fd_comfort_out, f, ZGW_DOMAIN_COMFORT);
    } else {
        comfort_enqueue(f);
    }
}

static void *rx_chassis_thread(void *arg)
{
    (void)arg;
    zgw_name_thread("rx-chassis");
    if (!gw.naive) {
        zgw_set_fifo_priority(gw.prio[ZGW_DOMAIN_SAFETY]);
    }
    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(gw.fd_in[ZGW_BUS_CHASSIS], frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("rx-chassis: read");
            exit(EXIT_FAILURE);
        }
        size_t cnt = (size_t)n / sizeof(frames[0]);
        pthread_mutex_lock(&gw.stats_lock);
        gw.stats.rx[ZGW_BUS_CHASSIS] += cnt;
        pthread_mutex_unlock(&gw.stats_lock);
        for (size_t i = 0; i < cnt; i++) {
            route_chassis_frame(&frames[i]);
        }
    }
    return NULL;
}

static void *fwd_comfort_thread(void *arg)
{
    (void)arg;
    zgw_name_thread("fwd-comfort");
    zgw_set_fifo_priority(gw.prio[ZGW_DOMAIN_COMFORT]);
    for (;;) {
        pthread_mutex_lock(&gw.cq_lock);
        while (gw.cq_head == gw.cq_tail) {
            pthread_cond_wait(&gw.cq_cond, &gw.cq_lock);
        }
        struct zgw_can_frame f = gw.cq[gw.cq_tail++ % QUEUE_SIZE];
        pthread_mutex_unlock(&gw.cq_lock);
        forward(gw.fd_comfort_out, &f, ZGW_DOMAIN_COMFORT);
    }
    return NULL;
}

#define REQ_RATE_PER_SEC 4 /* request routes: sustained frames per second */
#define REQ_BURST        4

/* Comfort -> chassis request route (e.g. HU_DriveModeRequest 0x340).  The
 * gateway is the only path between the domains, so it checks every request:
 * dlc of at least 1, value range (first byte 0..2, rest zero) and a token-bucket
 * rate limit.  Anything else is dropped and counted as a firewall drop. */
static void forward_request(const struct zgw_can_frame *f, uint64_t now)
{
    int ok = f->dlc >= 1 && f->data[0] <= 2;
    for (unsigned i = 1; ok && i < f->dlc; i++) {
        ok = f->data[i] == 0;
    }
    gw.req_tokens += (double)(now - gw.req_tokens_ts) / ZGW_NS_PER_SEC * REQ_RATE_PER_SEC;
    gw.req_tokens_ts = now;
    if (gw.req_tokens > REQ_BURST) {
        gw.req_tokens = REQ_BURST;
    }
    if (ok && gw.req_tokens >= 1.0) {
        gw.req_tokens -= 1.0;
        ok = write(gw.fd_req_out, f, sizeof(*f)) == (ssize_t)sizeof(*f);
    } else {
        ok = 0;
    }
    pthread_mutex_lock(&gw.stats_lock);
    if (ok) {
        gw.stats.req_forwarded++;
    } else {
        gw.stats.req_rejected++;
        gw.stats.dropped_firewall++;
        gw.stats.last_firewall_id = f->id;
    }
    pthread_mutex_unlock(&gw.stats_lock);
}

/* Comfort bus: local traffic plus explicit request routes.  A safety-domain id
 * appearing here means a compromised infotainment / comfort node is trying to
 * reach the chassis. */
static void *rx_comfort_thread(void *arg)
{
    (void)arg;
    zgw_name_thread("rx-comfort");
    if (!gw.naive) {
        zgw_set_fifo_priority(gw.prio[ZGW_DOMAIN_COMFORT]);
    }
    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(gw.fd_in[ZGW_BUS_COMFORT], frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("rx-comfort: read");
            exit(EXIT_FAILURE);
        }
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            const struct zgw_route *r = zgw_routes_find(&gw.routes, frames[i].id);
            pthread_mutex_lock(&gw.stats_lock);
            gw.stats.rx[ZGW_BUS_COMFORT]++;
            if (r != NULL && r->src != ZGW_BUS_COMFORT) {
                gw.stats.dropped_firewall++;
                gw.stats.last_firewall_id = frames[i].id;
            }
            pthread_mutex_unlock(&gw.stats_lock);
            if (r != NULL && r->src == ZGW_BUS_COMFORT && r->dst == ZGW_BUS_CHASSIS) {
                forward_request(&frames[i], zgw_now_ns());
            }
        }
    }
    return NULL;
}

/* ===========================================================================
 *  Control interface
 * =========================================================================== */

static void quarantine_add(uint32_t id, uint32_t duration_ms)
{
    uint64_t until = duration_ms ? zgw_now_ns() + duration_ms * ZGW_NS_PER_MS : 0;
    pthread_mutex_lock(&gw.q_lock);
    unsigned i;
    for (i = 0; i < gw.quarantine_count; i++) {
        if (gw.quarantine[i].id == id) {
            break; /* refresh an existing entry */
        }
    }
    if (i < ZGW_QUARANTINE_MAX) {
        gw.quarantine[i] = (struct quarantine){id, until};
        if (i == gw.quarantine_count) {
            gw.quarantine_count++;
            printf("gateway: QUARANTINE id 0x%X for %u ms\n", id & ZGW_CAN_EFF_MASK,
                   duration_ms);
            fflush(stdout);
        }
    }
    pthread_mutex_unlock(&gw.q_lock);
}

static void quarantine_expire(int release_all, uint32_t release_id)
{
    uint64_t now = zgw_now_ns();
    pthread_mutex_lock(&gw.q_lock);
    for (unsigned i = 0; i < gw.quarantine_count;) {
        struct quarantine *q = &gw.quarantine[i];
        if (release_all || q->id == release_id || (q->until_ns != 0 && now >= q->until_ns)) {
            printf("gateway: release id 0x%X\n", q->id & ZGW_CAN_EFF_MASK);
            fflush(stdout);
            *q = gw.quarantine[--gw.quarantine_count];
        } else {
            i++;
        }
    }
    pthread_mutex_unlock(&gw.q_lock);
}

static void fill_stats(struct zgw_gw_stats *out)
{
    pthread_mutex_lock(&gw.stats_lock);
    *out = gw.stats;
    pthread_mutex_unlock(&gw.stats_lock);

    out->uptime_ns = zgw_now_ns() - gw.start_ns;
    out->naive_mode = (uint32_t)gw.naive;
    for (int d = 0; d < ZGW_DOMAIN_COUNT; d++) {
        out->prio[d] = gw.naive ? 0 : gw.prio[d];
    }
    pthread_mutex_lock(&gw.cq_lock);
    out->queue_depth = gw.cq_head - gw.cq_tail;
    pthread_mutex_unlock(&gw.cq_lock);
    out->queue_max = QUEUE_SIZE;
    pthread_mutex_lock(&gw.q_lock);
    out->quarantine_count = gw.quarantine_count;
    for (unsigned i = 0; i < gw.quarantine_count; i++) {
        out->quarantine_id[i] = gw.quarantine[i].id;
    }
    pthread_mutex_unlock(&gw.q_lock);
}

static void reset_stats(void)
{
    pthread_mutex_lock(&gw.stats_lock);
    memset(&gw.stats, 0, sizeof(gw.stats));
    for (int d = 0; d < ZGW_DOMAIN_COUNT; d++) {
        zgw_lat_reset(&gw.stats.lat[d], deadline_ns[d]);
    }
    pthread_mutex_unlock(&gw.stats_lock);
}

static void print_stats(void)
{
    struct zgw_gw_stats st;
    fill_stats(&st);
    for (int d = 0; d < ZGW_DOMAIN_COUNT; d++) {
        const struct zgw_lat_stats *l = &st.lat[d];
        printf("  %-7s fwd %8llu  avg %5llu us  p99 <%5llu us  max %6llu us  miss %llu\n",
               zgw_domain_name((unsigned)d), (unsigned long long)st.forwarded[d],
               (unsigned long long)(l->count ? l->sum_ns / l->count / 1000 : 0),
               (unsigned long long)zgw_lat_percentile_us(l, 99),
               (unsigned long long)(l->max_ns / 1000), (unsigned long long)l->deadline_miss);
    }
    printf("  drops: unknown %llu  quarantine %llu  firewall %llu  queue %llu\n",
           (unsigned long long)st.dropped_unknown, (unsigned long long)st.dropped_quarantine,
           (unsigned long long)st.dropped_firewall, (unsigned long long)st.queue_overflow);
    fflush(stdout);
}

static void serve(name_attach_t *att)
{
    union {
        struct _pulse pulse;
        uint16_t type;
        struct zgw_msg_hdr hdr;
        struct zgw_msg_quarantine q;
    } msg;
    struct zgw_heartbeat hb;
    zgw_heartbeat_init(&hb);
    unsigned ticks = 0;

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceive");
            exit(EXIT_FAILURE);
        }

        if (rcvid == 0) { /* pulse */
            switch (msg.pulse.code) {
            case ZGW_PULSE_TICK:
                zgw_heartbeat_beat(&hb);
                quarantine_expire(0, 0);
                if (gw.verbose && ++ticks % (1000 / ZGW_HEARTBEAT_MS) == 0) {
                    print_stats();
                }
                break;
            case _PULSE_CODE_DISCONNECT: /* a client went away */
                ConnectDetach(msg.pulse.scoid);
                break;
            default:
                break;
            }
            continue;
        }

        /* name_open() sends a connect message; accept it. */
        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {
            MsgError(rcvid, ENOSYS); /* other system messages: not a file */
            continue;
        }

        /* Reading statistics is open to every ZGW service. Changing what the
         * gateway forwards is not: quarantine/release only from the IDS, and
         * root (zgw-ctl on the console). The kernel tells us who is asking. */
        if (msg.hdr.type == ZGW_MSG_GW_QUARANTINE || msg.hdr.type == ZGW_MSG_GW_RELEASE ||
            msg.hdr.type == ZGW_MSG_GW_RESET_STATS) {
            pid_t pid = 0;
            uid_t uid = zgw_sender(rcvid, &pid);
            if (uid != 0 && uid != ZGW_UID_IDS) {
                fprintf(stderr, "gateway: DENIED control message %u from pid %d uid %d\n",
                        (unsigned)msg.hdr.type, (int)pid, (int)uid);
                MsgError(rcvid, EPERM);
                continue;
            }
        }
        switch (msg.hdr.type) {
        case ZGW_MSG_GW_GET_STATS: {
            struct zgw_gw_stats st;
            fill_stats(&st);
            MsgReply(rcvid, EOK, &st, sizeof(st));
            break;
        }
        case ZGW_MSG_GW_RESET_STATS:
            reset_stats();
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        case ZGW_MSG_GW_QUARANTINE:
            quarantine_add(msg.q.id, msg.q.duration_ms);
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        case ZGW_MSG_GW_RELEASE:
            quarantine_expire(msg.q.id == 0, msg.q.id);
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        default:
            MsgError(rcvid, ENOSYS);
            break;
        }
    }
}

/* ===========================================================================
 *  Start-up
 * =========================================================================== */

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-r routes.conf] [-s safety_prio] [-c comfort_prio] [-N] [-v]\n"
            "  -r  routing table (default %s)\n"
            "  -s  SCHED_FIFO priority of the safety path   (default %d)\n"
            "  -c  SCHED_FIFO priority of the comfort path  (default %d)\n"
            "  -N  naive mode: no priorities, single forwarding thread (for comparison)\n"
            "  -v  print statistics every second\n",
            prog, ZGW_ROUTES_DEFAULT, gw.prio[0], gw.prio[1]);
}

static int open_bus(unsigned bus, int flags)
{
    int fd = zgw_vcan_open(bus, flags);
    if (fd == -1) {
        fprintf(stderr, "gateway: /dev/vcan%u: %s (is devc-vcan running?)\n", bus,
                strerror(errno));
        exit(EXIT_FAILURE);
    }
    return fd;
}

static void start_thread(void *(*fn)(void *))
{
    pthread_t tid;
    int err = pthread_create(&tid, NULL, fn, NULL);
    if (err != EOK) {
        fprintf(stderr, "gateway: pthread_create: %s\n", strerror(err));
        exit(EXIT_FAILURE);
    }
}

int main(int argc, char **argv)
{
    const char *routes_path = ZGW_ROUTES_DEFAULT;
    int opt;
    while ((opt = getopt(argc, argv, "r:s:c:Nvh")) != -1) {
        switch (opt) {
        case 'r': routes_path = optarg; break;
        case 's': gw.prio[ZGW_DOMAIN_SAFETY] = atoi(optarg); break;
        case 'c': gw.prio[ZGW_DOMAIN_COMFORT] = atoi(optarg); break;
        case 'N': gw.naive = 1; break;
        case 'v': gw.verbose = 1; break;
        default: usage(argv[0]); return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (zgw_routes_load(routes_path, &gw.routes) != 0) {
        return EXIT_FAILURE;
    }

    gw.fd_in[ZGW_BUS_CHASSIS] = open_bus(ZGW_BUS_CHASSIS, O_RDONLY);
    gw.fd_out[ZGW_BUS_REAR] = open_bus(ZGW_BUS_REAR, O_WRONLY);
    /* ONE node on the comfort bus for both directions, like a real CAN
     * controller: devc-vcan never echoes a node's own frames back to it, so
     * rx-comfort does not see what fwd-comfort forwarded - and any chassis id
     * that does show up on the comfort bus was sent by someone else. */
    gw.fd_in[ZGW_BUS_COMFORT] = open_bus(ZGW_BUS_COMFORT, O_RDWR);
    gw.fd_out[ZGW_BUS_COMFORT] = gw.fd_comfort_out = gw.fd_in[ZGW_BUS_COMFORT];
    /* separate write-only node on the chassis bus for request routes */
    gw.fd_req_out = open_bus(ZGW_BUS_CHASSIS, O_WRONLY);
    gw.req_tokens = REQ_BURST;
    gw.req_tokens_ts = zgw_now_ns();

    name_attach_t *att = name_attach(NULL, ZGW_GATEWAY_NAME, 0);
    if (att == NULL) {
        perror("gateway: name_attach (already running?)");
        return EXIT_FAILURE;
    }
    if (zgw_start_tick_timer(att->chid, ZGW_HEARTBEAT_MS, 50) != 0) {
        perror("gateway: timer");
        return EXIT_FAILURE;
    }

    gw.start_ns = zgw_now_ns();
    reset_stats();
    start_thread(rx_chassis_thread);
    start_thread(rx_comfort_thread);
    if (!gw.naive) {
        start_thread(fwd_comfort_thread);
    }

    printf("zgw-gateway %s: %u routes, %s (safety prio %d, comfort prio %d)\n", ZGW_VERSION,
           gw.routes.count, gw.naive ? "NAIVE mode" : "prioritised",
           gw.naive ? 0 : gw.prio[0], gw.naive ? 0 : gw.prio[1]);
    fflush(stdout);
    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-gateway", ZGW_UID_GATEWAY);

    serve(att);
    return EXIT_SUCCESS;
}
