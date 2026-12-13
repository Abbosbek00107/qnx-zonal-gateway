/*
 * zgw-ids - CAN intrusion detection for the zonal gateway.
 *
 * Listens passively on the chassis and comfort buses (like an IDS tap) and
 * checks every frame against the expectations in config/routes.conf:
 *
 *   UNKNOWN_ID  id not in the table appears on the chassis bus
 *   E2E         bad checksum, or an alive counter that repeats / goes backwards
 *               (spoofed or replayed frames)
 *   RATE        a periodic message arrives clearly faster than its period
 *               (frames injected next to the real sender)
 *   FLOOD       bus load far above the designed load (denial of service)
 *   TIMEOUT     a periodic message stopped (sender silenced / bus-off attack)
 *   FIREWALL    a comfort-bus node used a chassis-domain id
 *   HMI         reported by zgw-hmi-bridge: the head unit (Android) sent a
 *               command outside its allowlist or above its rate limit
 *
 * Response policy (-q):
 *   comfort (default)  quarantine attacked ids that are forwarded to the comfort
 *                      domain; safety ids are only reported - silently dropping
 *                      brake data on a false positive is worse than the attack
 *   all / none         quarantine every attacked id / never
 * Quarantine = synchronous MsgSend() to zgw-gateway.  The gateway thread that
 * handles it runs at the IDS thread's priority (priority inheritance).
 *
 * Alerts are kept in a ring and served on the name "zgw-ids".
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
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
#include "zgw/util.h"
#include "zgw/zgw.h"

#define ALERT_RING      256
#define WINDOW_MS       500  /* rate / flood evaluation window          */
#define LEARN_MS        2000 /* no timing alerts right after start-up   */
#define REPEAT_MS       1000 /* same alert (type, id, bus) at most 1/s  */
#define QUARANTINE_MS   10000
#define TALKERS         64   /* ids tracked per window for flood source */
#define IDS_BUSES       2    /* chassis + comfort                       */

enum policy { POLICY_NONE, POLICY_COMFORT, POLICY_ALL };

/* Per (bus, route) expectations and observations. */
struct track {
    uint64_t last_ts;
    uint32_t window_count;
    uint8_t last_counter;
    uint8_t seen;
    uint8_t timed_out;
    uint8_t e2e_errors; /* in the current window */
};

struct talker {
    uint32_t id;
    uint32_t count;
};

static struct {
    struct zgw_routes routes;
    enum policy policy;
    int prio;
    uint32_t flood_fps;
    uint64_t start_ns;
    int gw_coid; /* used by both rx threads under `lock` */

    pthread_mutex_t lock;
    struct track track[IDS_BUSES][ZGW_MAX_ROUTES];
    uint32_t bus_window_count[IDS_BUSES];
    struct talker talkers[IDS_BUSES][TALKERS];
    struct zgw_ids_stats stats;

    struct zgw_alert ring[ALERT_RING];
    uint64_t next_seq;
} ids = {
    .policy = POLICY_COMFORT,
    .prio = 50,
    .flood_fps = 2000,
    .gw_coid = -1,
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .next_seq = 1,
};

/* ===========================================================================
 *  Alerts (caller holds ids.lock)
 * =========================================================================== */

static struct zgw_alert *find_recent(unsigned type, uint32_t id, unsigned bus, uint64_t now)
{
    /* Alert with sequence number s lives in slot (s - 1) % ALERT_RING; walk from
     * the newest (next_seq - 1) backwards while it is still in the ring. */
    for (uint64_t s = ids.next_seq - 1; s >= 1 && s + ALERT_RING >= ids.next_seq; s--) {
        struct zgw_alert *a = &ids.ring[(s - 1) % ALERT_RING];
        if (now - a->ts_ns > REPEAT_MS * ZGW_NS_PER_MS) {
            break; /* ring is ordered by time */
        }
        if (a->type == type && a->id == id && a->bus == bus) {
            return a;
        }
    }
    return NULL;
}

static int should_quarantine(unsigned type, uint32_t id)
{
    if (ids.policy == POLICY_NONE || type == ZGW_ALERT_UNKNOWN_ID ||
        type == ZGW_ALERT_TIMEOUT || type == ZGW_ALERT_FIREWALL || type == ZGW_ALERT_HMI ||
        type == ZGW_ALERT_PLAUSIBILITY) {
        return 0;
    }
    const struct zgw_route *r = zgw_routes_find(&ids.routes, id);
    if (r == NULL || r->dst == ZGW_ROUTE_LOCAL) {
        return 0; /* the gateway does not forward it anyway */
    }
    return ids.policy == POLICY_ALL || r->domain == ZGW_DOMAIN_COMFORT;
}

static void raise_alert(unsigned type, uint32_t id, unsigned bus, const char *fmt, ...)
{
    uint64_t now = zgw_now_ns();
    ids.stats.alerts_by_type[type]++;

    struct zgw_alert *prev = find_recent(type, id, bus, now);
    if (prev != NULL) {
        prev->count++; /* aggregate bursts into one alert */
        return;
    }

    struct zgw_alert *a = &ids.ring[(ids.next_seq - 1) % ALERT_RING];
    memset(a, 0, sizeof(*a));
    a->seq = ids.next_seq++;
    a->ts_ns = now;
    a->id = id;
    a->bus = (uint8_t)bus;
    a->type = (uint8_t)type;
    a->count = 1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->text, sizeof(a->text), fmt, ap);
    va_end(ap);
    ids.stats.alerts_total++;

    if (should_quarantine(type, id)) {
        struct zgw_msg_quarantine q = {.hdr.type = ZGW_MSG_GW_QUARANTINE,
                                       .id = id,
                                       .duration_ms = QUARANTINE_MS,
                                       .reason = type};
        if (zgw_request(&ids.gw_coid, ZGW_GATEWAY_NAME, &q, sizeof(q), NULL, 0) == 0) {
            a->action = ZGW_ACTION_QUARANTINE;
        }
    }
    printf("ALERT #%llu vcan%u %-10s id 0x%03X  %s%s\n", (unsigned long long)a->seq, bus,
           zgw_alert_name(type), id & ZGW_CAN_EFF_MASK, a->text,
           a->action == ZGW_ACTION_QUARANTINE ? "  -> quarantined" : "");
    fflush(stdout);
}

/* ===========================================================================
 *  Per-frame checks (caller holds ids.lock)
 * =========================================================================== */

static void count_talker(unsigned bus, uint32_t id)
{
    struct talker *t = ids.talkers[bus];
    for (unsigned i = 0; i < TALKERS; i++) {
        if (t[i].count == 0 || t[i].id == id) {
            t[i].id = id;
            t[i].count++;
            return;
        }
    }
}

static void check_e2e(struct track *tr, const struct zgw_can_frame *f, unsigned bus)
{
    if (f->dlc < 8) {
        raise_alert(ZGW_ALERT_E2E, f->id, bus, "short frame (dlc %u)", f->dlc);
        return;
    }
    uint8_t expect = zgw_e2e_checksum(zgw_can_id(f), f->data);
    if (f->data[ZGW_E2E_CHECKSUM_BYTE] != expect) {
        raise_alert(ZGW_ALERT_E2E, f->id, bus, "checksum %02X, expected %02X",
                    f->data[ZGW_E2E_CHECKSUM_BYTE], expect);
        return;
    }
    uint8_t ctr = f->data[ZGW_E2E_COUNTER_BYTE] & 0x0F;
    if (tr->seen) {
        uint8_t delta = (uint8_t)((ctr - tr->last_counter) & 0x0F);
        /* delta 1 = normal, 2..3 = a few frames lost (tolerated).
         * 0 = repeated (replay), large = out of order (two senders). */
        if (delta == 0 || delta > 3) {
            if (++tr->e2e_errors >= 2) {
                raise_alert(ZGW_ALERT_E2E, f->id, bus, "alive counter %u after %u", ctr,
                            tr->last_counter);
            }
        }
    }
    tr->last_counter = ctr;
}

static void inspect(const struct zgw_can_frame *f, unsigned bus)
{
    ids.stats.frames_inspected++;
    ids.bus_window_count[bus]++;
    count_talker(bus, f->id);

    const struct zgw_route *r = zgw_routes_find(&ids.routes, f->id);
    if (r == NULL) {
        if (bus == ZGW_BUS_CHASSIS) {
            raise_alert(ZGW_ALERT_UNKNOWN_ID, f->id, bus, "not in routing table");
        }
        return;
    }
    /* Expected on this bus: originates here, or the gateway forwards it here. */
    int expected = (r->src == bus) || (r->dst == (int)bus);
    if (!expected) {
        if (bus == ZGW_BUS_COMFORT) {
            raise_alert(ZGW_ALERT_FIREWALL, f->id, bus, "%s sent from comfort bus", r->name);
        } else {
            raise_alert(ZGW_ALERT_UNKNOWN_ID, f->id, bus, "%s on wrong bus", r->name);
        }
        return;
    }

    struct track *tr = &ids.track[bus][r - ids.routes.route];
    if (r->e2e) {
        check_e2e(tr, f, bus);
    }
    if (tr->timed_out && r->src == bus) {
        tr->timed_out = 0;
        printf("ids: %s (0x%X) is back\n", r->name, r->id & ZGW_CAN_EFF_MASK);
        fflush(stdout);
    }
    tr->seen = 1;
    tr->last_ts = f->ts_ns;
    tr->window_count++;
}

static void *rx_thread(void *arg)
{
    unsigned bus = (unsigned)(uintptr_t)arg;
    char name[16];
    snprintf(name, sizeof(name), "rx-vcan%u", bus);
    zgw_name_thread(name);
    zgw_set_fifo_priority(ids.prio);

    int fd = zgw_vcan_open(bus, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "ids: vcan%u: %s\n", bus, strerror(errno));
        exit(EXIT_FAILURE);
    }
    struct zgw_can_frame frames[64];
    for (;;) {
        ssize_t n = read(fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("ids: read");
            exit(EXIT_FAILURE);
        }
        pthread_mutex_lock(&ids.lock);
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            inspect(&frames[i], bus);
        }
        pthread_mutex_unlock(&ids.lock);
    }
    return NULL;
}

/* ===========================================================================
 *  Window evaluation (timer pulse, every WINDOW_MS)
 * =========================================================================== */

static void evaluate_window(void)
{
    uint64_t now = zgw_now_ns();
    int learning = now - ids.start_ns < LEARN_MS * ZGW_NS_PER_MS;

    pthread_mutex_lock(&ids.lock);
    ids.stats.learning = (uint32_t)learning;
    for (unsigned bus = 0; bus < IDS_BUSES; bus++) {
        uint32_t fps = ids.bus_window_count[bus] * (1000 / WINDOW_MS);
        ids.stats.bus_load_fps[bus] = fps;

        if (!learning && fps > ids.flood_fps) {
            struct talker *top = &ids.talkers[bus][0];
            for (unsigned i = 1; i < TALKERS; i++) {
                if (ids.talkers[bus][i].count > top->count) {
                    top = &ids.talkers[bus][i];
                }
            }
            raise_alert(ZGW_ALERT_FLOOD, top->id, bus, "%u fps (limit %u), top id %u%%", fps,
                        ids.flood_fps, ids.bus_window_count[bus] ? top->count * 100 / ids.bus_window_count[bus] : 0);
        }

        for (unsigned i = 0; i < ids.routes.count; i++) {
            const struct zgw_route *r = &ids.routes.route[i];
            struct track *tr = &ids.track[bus][i];
            if (r->period_ms != 0 && !learning && tr->seen) {
                uint32_t expected = WINDOW_MS / r->period_ms;
                if (tr->window_count > expected + expected / 2 + 3) {
                    raise_alert(ZGW_ALERT_RATE, r->id, bus, "%u frames/%ums, expected %u",
                                tr->window_count, WINDOW_MS, expected);
                }
                uint64_t limit = (r->period_ms * 5 > 100 ? r->period_ms * 5 : 100) * ZGW_NS_PER_MS;
                if (r->src == bus && !tr->timed_out && now - tr->last_ts > limit) {
                    tr->timed_out = 1;
                    raise_alert(ZGW_ALERT_TIMEOUT, r->id, bus, "%s silent for %llu ms",
                                r->name, (unsigned long long)((now - tr->last_ts) / ZGW_NS_PER_MS));
                }
            }
            tr->window_count = 0;
            tr->e2e_errors = 0;
        }
        ids.bus_window_count[bus] = 0;
        memset(ids.talkers[bus], 0, sizeof(ids.talkers[bus]));
    }
    pthread_mutex_unlock(&ids.lock);
}

/* ===========================================================================
 *  Server
 * =========================================================================== */

static void reply_alerts(int rcvid, uint64_t since)
{
    struct zgw_alerts_reply rep;
    memset(&rep, 0, sizeof(rep));
    pthread_mutex_lock(&ids.lock);
    uint64_t oldest = ids.next_seq > ALERT_RING ? ids.next_seq - ALERT_RING : 1;
    uint64_t s = since + 1 > oldest ? since + 1 : oldest;
    for (; s < ids.next_seq && rep.count < ZGW_ALERTS_PER_REPLY; s++) {
        rep.alert[rep.count++] = ids.ring[(s - 1) % ALERT_RING];
    }
    rep.latest_seq = ids.next_seq - 1;
    pthread_mutex_unlock(&ids.lock);
    MsgReply(rcvid, EOK, &rep, sizeof(rep));
}

static void serve(name_attach_t *att)
{
    union {
        struct _pulse pulse;
        uint16_t type;
        struct zgw_msg_hdr hdr;
        struct zgw_msg_get_alerts get;
        struct zgw_msg_ids_report report;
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
            perror("ids: MsgReceive");
            exit(EXIT_FAILURE);
        }
        if (rcvid == 0) {
            if (msg.pulse.code == ZGW_PULSE_TICK) {
                zgw_heartbeat_beat(&hb);
                if (++ticks % (WINDOW_MS / ZGW_HEARTBEAT_MS) == 0) {
                    evaluate_window();
                }
            } else if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }
        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        switch (msg.hdr.type) {
        case ZGW_MSG_IDS_GET_ALERTS:
            reply_alerts(rcvid, msg.get.since_seq);
            break;
        case ZGW_MSG_IDS_GET_STATS: {
            struct zgw_ids_stats st;
            pthread_mutex_lock(&ids.lock);
            st = ids.stats;
            pthread_mutex_unlock(&ids.lock);
            MsgReply(rcvid, EOK, &st, sizeof(st));
            break;
        }
        case ZGW_MSG_IDS_REPORT: {
            /* A sensor outside the bus tap (zgw-hmi-bridge) blocked something.
             * The message is served at the reporter's priority. */
            struct zgw_msg_ids_report *r = &msg.report;
            if (r->type < ZGW_ALERT_UNKNOWN_ID || r->type > ZGW_ALERT_LAST ||
                r->bus >= ZGW_VCAN_MAX_BUSES) {
                MsgError(rcvid, EINVAL);
                break;
            }
            /* Only the two external sensors may report, and only their own alert
             * type: a report can never make the IDS quarantine a bus id. */
            uid_t uid = zgw_sender(rcvid, NULL);
            int allowed = uid == 0 || (uid == ZGW_UID_HMI && r->type == ZGW_ALERT_HMI) ||
                          (uid == ZGW_UID_COMFORT && r->type == ZGW_ALERT_PLAUSIBILITY);
            if (!allowed) {
                fprintf(stderr, "ids: DENIED report type %u from uid %d\n", r->type, (int)uid);
                MsgError(rcvid, EPERM);
                break;
            }
            r->text[sizeof(r->text) - 1] = '\0';
            pthread_mutex_lock(&ids.lock);
            raise_alert(r->type, r->id, r->bus, "%s", r->text);
            pthread_mutex_unlock(&ids.lock);
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        default:
            MsgError(rcvid, ENOSYS);
            break;
        }
    }
}

int main(int argc, char **argv)
{
    const char *routes_path = ZGW_ROUTES_DEFAULT;
    int opt;
    while ((opt = getopt(argc, argv, "r:q:p:f:h")) != -1) {
        switch (opt) {
        case 'r': routes_path = optarg; break;
        case 'p': ids.prio = atoi(optarg); break;
        case 'f': ids.flood_fps = (uint32_t)atoi(optarg); break;
        case 'q':
            ids.policy = strcmp(optarg, "all") == 0    ? POLICY_ALL
                         : strcmp(optarg, "none") == 0 ? POLICY_NONE
                                                       : POLICY_COMFORT;
            break;
        default:
            fprintf(stderr,
                    "usage: %s [-r routes.conf] [-q comfort|all|none] [-p prio] [-f flood_fps]\n",
                    argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (zgw_routes_load(routes_path, &ids.routes) != 0) {
        return EXIT_FAILURE;
    }

    name_attach_t *att = name_attach(NULL, ZGW_IDS_NAME, 0);
    if (att == NULL) {
        perror("ids: name_attach (already running?)");
        return EXIT_FAILURE;
    }
    if (zgw_start_tick_timer(att->chid, ZGW_HEARTBEAT_MS, 50) != 0) {
        perror("ids: timer");
        return EXIT_FAILURE;
    }
    ids.start_ns = zgw_now_ns();

    for (unsigned bus = 0; bus < IDS_BUSES; bus++) {
        pthread_t tid;
        pthread_create(&tid, NULL, rx_thread, (void *)(uintptr_t)bus);
    }
    static const char *const pol[] = {"none", "comfort", "all"};
    printf("zgw-ids %s: %u routes, quarantine policy '%s', flood limit %u fps\n", ZGW_VERSION,
           ids.routes.count, pol[ids.policy], ids.flood_fps);
    fflush(stdout);
    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-ids", ZGW_UID_IDS);

    serve(att);
    return EXIT_SUCCESS;
}
