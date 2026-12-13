/*
 * zgw-cluster - instrument-cluster service on the safety side of the cockpit.
 *
 * In production cockpits the driver display (speed, gear, warning lamps) runs
 * on the safety OS, separate from infotainment: if Android crashes, the speed
 * is still shown.  This process is that service on QNX.  It reads the chassis
 * bus directly (read-only), decides what may be shown, and streams the result
 * to the cluster renderer on the host (UDP JSON, 20 Hz):
 *
 *   vcan0 (chassis) --read--> zgw-cluster --UDP 29538--> host/cluster (browser)
 *                                 | MsgSend GW_GET_STATS / IDS_GET_STATS
 *                                 v
 *                     zgw-gateway, zgw-ids  (quarantine list, alerts)
 *
 * Display rules (safety-relevant, enforced here and not in the renderer):
 *  - Speed comes from ECM_Vehicle (0x200) only if its E2E checksum is valid,
 *    its alive counter advances, it is fresh (< 200 ms) and the gateway has
 *    not quarantined it.  Otherwise the cluster falls back to the ESC wheel
 *    speeds (0x120) and marks the value "degraded".  If both are missing,
 *    speed is null: the renderer shows "--", never an old number.
 *  - Every other group has its own freshness limit (3 x period) -> null.
 *  - Warning lamps are computed here: low tyre pressure (< 1.9 bar), security
 *    (new IDS attack alert in the last 10 s; TIMEOUT counts as a fault, not an
 *    attack), speed-source fault, low fuel, brake.
 *  - Seat-belt reminder (SRS_Status 0x250), in the spirit of Euro NCAP: with
 *    READY on, an unbuckled driver (or an occupied, unbuckled passenger seat)
 *    lights the lamp; from 25 km/h it flashes with a chime, and after 30 s the
 *    chime gets faster. Once triggered it stays until buckled. No SRS data
 *    counts as unbuckled (fail-safe).
 *  - Door ajar (ZCU_DoorStatus 0x260, from the front zone controller): an
 *    open door or tailgate is shown on the car outline; above 5 km/h it is a
 *    critical warning with a chime.
 *  - Hybrid state (VCU_Powertrain): EV, Hybrid (engine helps) or Charging.
 *  - Post-crash: the cluster also listens (read-only) to the comfort bus for
 *    BCM_Status 0x350 - what the body controller actually DID after a crash
 *    (doors unlocked, hazard lights, its measured response time) and the
 *    lock state. The cluster shows the BCM's result, not the raw airbag frame.
 *  - Odometer and trip computer are integrated here from the trusted speed.
 *    The odometer is persisted (write temp file + rename, atomic) so it
 *    survives a crash, a watchdog restart or a reboot.
 *
 * Runs at FIFO 45: above the comfort ECUs and the head-unit bridge, below the
 * IDS and the gateway safety path.  Supervised by zgw-watchdog (heartbeats).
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
#include <sys/neutrino.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "zgw/privilege.h"
#include "zgw/can.h"
#include "zgw/ipc.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

#define CLUSTER_PORT    29538
#define TICK_MS         50 /* 20 Hz display stream */
#define SPEED_FRESH_MS  200
#define TPMS_LOW_BAR    1.9
#define SECURITY_LAMP_S 10
#define BELT_SPEED_KMH  25.0 /* belt reminder escalates from this speed  */
#define BELT_ESCALATE_S 30   /* ... and once more after this many seconds */
#define DOOR_MOVING_KMH 5.0  /* door ajar becomes critical above this     */
#define ODO_SAVE_M      100.0 /* persist every 100 m ... */
#define ODO_SAVE_S      10    /* ... or every 10 s while moving */

static const char *const GEARS[] = {"P", "R", "N", "D"};
static const char *const MODES[] = {"Eco", "Comfort", "Sport", "?"};
static const char *const WHEEL[] = {"FL", "FR", "RL", "RR"};
static const char *const HYBRID[] = {"EV", "Hybrid", "Charging", "?"};

/* ---- Raw inputs, written by the bus thread -------------------------------- */
static struct {
    pthread_mutex_t lock;
    /* ECM_Vehicle 0x200, E2E protected */
    double ecm_speed, rpm;
    uint64_t ecm_ts;
    int ecm_last_ctr;
    uint64_t e2e_rejected, ctr_rejected;
    /* ESC_WheelSpeeds 0x120 */
    double wheel_speed;
    uint64_t wheel_ts;
    /* ESC_Brake 0x100 */
    int brake_pedal, abs_active;
    uint64_t brake_ts;
    /* ECM_Engine 0x210 */
    double coolant, fuel, outside;
    uint64_t engine_ts;
    /* VCU_Powertrain 0x230 */
    int gear, ready;
    double soc, power_kw;
    int range_ev, range_fuel;
    int hybrid;
    uint64_t vcu_ts;
    /* SRS_Status 0x250 */
    int belt_driver, belt_pass, pass_occupied;
    uint64_t srs_ts;
    /* ZCU_DoorStatus 0x260: bit 0..3 FL FR RL RR, bit 4 tailgate */
    int doors;
    uint64_t door_ts;
    /* VCU_DriveMode 0x234 */
    int mode;
    uint64_t mode_ts;
    /* BCM_Status 0x350 (comfort bus) */
    int bcm_crash, hazard, locked;
    unsigned crash_us;
    uint64_t bcm_ts;
    /* TPMS_Status 0x240 */
    double tyre_bar[4];
    int tyre_c[4];
    uint64_t tpms_ts;
} in = {.lock = PTHREAD_MUTEX_INITIALIZER, .ecm_last_ctr = -1};

/* ---- Derived state, owned by the tick thread ------------------------------ */
static struct {
    double odo_km;
    double odo_saved_km;
    uint64_t odo_saved_ns;
    int was_ready;
    uint64_t trip_start_ns;
    double trip_km;
    double trip_kwh;
    double trip_moving_s;
    int ids_seen;                           /* first IDS snapshot taken */
    uint64_t ids_by_type[ZGW_ALERT_LAST + 1]; /* previous snapshot        */
    uint64_t security_until_ns;
    uint64_t belt_since_ns; /* belt reminder escalated (speed reached) at */
    char last_alert[24];
} st;

static const char *odo_path = "/data/zgw/var/odometer";
static int ids_coid = -1, gw_coid = -1;
static int fd_body = -1; /* comfort bus, read-only: BCM status */

static int fresh(uint64_t ts, uint64_t now, unsigned ms)
{
    return ts != 0 && now - ts < ms * ZGW_NS_PER_MS;
}

/* ---- Odometer persistence ------------------------------------------------- */

static void odo_load(void)
{
    FILE *f = fopen(odo_path, "r");
    double km = 0;
    if (f != NULL) {
        if (fscanf(f, "%lf", &km) != 1 || km < 0 || km > 9999999) {
            km = 0;
        }
        fclose(f);
    } else {
        km = 12480.0; /* a plausible first value for a demo car */
    }
    st.odo_km = st.odo_saved_km = km;
}

static void odo_save(uint64_t now)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", odo_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd == -1) {
        return;
    }
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%.3f\n", st.odo_km);
    int ok = write(fd, buf, (size_t)n) == n && fsync(fd) == 0;
    close(fd);
    if (ok && rename(tmp, odo_path) == 0) { /* atomic: old or new, never half */
        st.odo_saved_km = st.odo_km;
        st.odo_saved_ns = now;
    }
}

static void make_parent_dir(const char *path)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) {
        return;
    }
    *slash = '\0';
    for (char *p = dir + 1; *p; p++) { /* mkdir -p */
        if (*p == '/') {
            *p = '\0';
            mkdir(dir, 0755);
            *p = '/';
        }
    }
    mkdir(dir, 0755);
}

/* ---- Bus thread ------------------------------------------------------------- */

static void decode(const struct zgw_can_frame *f, uint64_t now)
{
    const uint8_t *d = f->data;
    /* The cluster is a chassis-side display: everything but the BCM's status is
     * taken from the chassis bus only, never from copies on the comfort bus. */
    if (f->bus != ZGW_BUS_CHASSIS && zgw_can_id(f) != 0x350) {
        return;
    }
    switch (zgw_can_id(f)) {
    case 0x200: {
        if (f->dlc < 8 || zgw_e2e_checksum(0x200, d) != d[ZGW_E2E_CHECKSUM_BYTE]) {
            in.e2e_rejected++; /* forged or corrupted: never displayed */
            return;
        }
        int ctr = d[ZGW_E2E_COUNTER_BYTE] & 0x0F;
        if (in.ecm_last_ctr >= 0 && now - in.ecm_ts < SPEED_FRESH_MS * ZGW_NS_PER_MS &&
            ctr != ((in.ecm_last_ctr + 1) & 0x0F)) {
            /* repeated / jumping counter: a second sender is on the bus */
            in.ctr_rejected++;
            in.ecm_last_ctr = ctr;
            return;
        }
        in.ecm_last_ctr = ctr;
        in.ecm_speed = (d[0] | d[1] << 8) * 0.01;
        in.rpm = (d[2] | d[3] << 8) * 0.25;
        in.ecm_ts = now;
        break;
    }
    case 0x120: {
        double sum = 0;
        for (int i = 0; i < 4; i++) {
            sum += (d[2 * i] | d[2 * i + 1] << 8) * 0.01;
        }
        in.wheel_speed = sum / 4;
        in.wheel_ts = now;
        break;
    }
    case 0x100:
        in.brake_pedal = d[2] & 1;
        in.abs_active = d[2] >> 1 & 1;
        in.brake_ts = now;
        break;
    case 0x210:
        in.coolant = d[0] - 40.0;
        in.fuel = d[1] * 0.4;
        in.outside = d[2] * 0.5 - 40.0;
        in.engine_ts = now;
        break;
    case 0x230:
        in.gear = d[0] & 7;
        in.ready = d[0] >> 3 & 1;
        in.soc = d[1] * 0.5;
        in.range_ev = d[2] | (d[3] & 0x03) << 8;
        in.range_fuel = d[3] >> 2 | (d[4] & 0x0F) << 6;
        in.power_kw = (int8_t)d[5];
        in.hybrid = d[6] & 3;
        in.vcu_ts = now;
        break;
    case 0x250:
        in.belt_driver = d[0] & 1;
        in.belt_pass = d[0] >> 1 & 1;
        in.pass_occupied = d[0] >> 2 & 1;
        in.srs_ts = now;
        break;
    case 0x260:
        if (f->bus == ZGW_BUS_CHASSIS) {
            in.doors = d[0] & 0x1F;
            in.door_ts = now;
        }
        break;
    case 0x350:
        if (f->bus == ZGW_BUS_COMFORT) {
            in.locked = d[3] & 1;
            in.bcm_crash = d[5] & 1;
            in.hazard = d[5] >> 1 & 1;
            in.crash_us = (unsigned)(d[6] | d[7] << 8);
            in.bcm_ts = now;
        }
        break;
    case 0x234:
        in.mode = d[0] & 3;
        in.mode_ts = now;
        break;
    case 0x240:
        for (int i = 0; i < 4; i++) {
            in.tyre_bar[i] = d[i] * 0.02;
            in.tyre_c[i] = d[4 + i] - 40;
        }
        in.tpms_ts = now;
        break;
    default:
        break;
    }
}

static void *bus_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    zgw_name_thread(fd == fd_body ? "cluster-rx-body" : "cluster-rx");
    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("cluster: read");
            exit(EXIT_FAILURE);
        }
        uint64_t now = zgw_now_ns();
        pthread_mutex_lock(&in.lock);
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            decode(&frames[i], now);
        }
        pthread_mutex_unlock(&in.lock);
    }
    return NULL;
}

/* ---- Tick: trust decisions, trip computer, JSON frame ----------------------- */

struct jbuf {
    char buf[2048];
    int len;
};

static void jb(struct jbuf *j, const char *fmt, ...)
{
    if (j->len >= (int)sizeof(j->buf)) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    j->len += vsnprintf(j->buf + j->len, sizeof(j->buf) - (size_t)j->len, fmt, ap);
    va_end(ap);
}

static int speed_quarantined(const struct zgw_gw_stats *gs)
{
    for (uint32_t i = 0; i < gs->quarantine_count && i < ZGW_QUARANTINE_MAX; i++) {
        if (gs->quarantine_id[i] == 0x200) {
            return 1;
        }
    }
    return 0;
}

static void tick(struct jbuf *j, uint64_t now, double dt)
{
    /* Gateway + IDS health via QNX message passing (served at our priority). */
    struct zgw_msg_hdr greq = {.type = ZGW_MSG_GW_GET_STATS};
    struct zgw_gw_stats gs;
    int gw_ok = zgw_request(&gw_coid, ZGW_GATEWAY_NAME, &greq, sizeof(greq), &gs, sizeof(gs)) == 0;
    struct zgw_msg_hdr ireq = {.type = ZGW_MSG_IDS_GET_STATS};
    struct zgw_ids_stats is;
    int ids_ok = zgw_request(&ids_coid, ZGW_IDS_NAME, &ireq, sizeof(ireq), &is, sizeof(is)) == 0;
    if (ids_ok) {
        /* New events since the last tick?  Name the type with most new events. */
        unsigned best = 0;
        uint64_t best_delta = 0;
        for (unsigned t = 1; t <= ZGW_ALERT_LAST; t++) {
            uint64_t delta = is.alerts_by_type[t] - st.ids_by_type[t];
            /* TIMEOUT is an ECU fault (silent sender), not an attack: no security lamp */
            if (st.ids_seen && t != ZGW_ALERT_TIMEOUT && is.alerts_by_type[t] >= st.ids_by_type[t] &&
                delta > best_delta) {
                best = t;
                best_delta = delta;
            }
            st.ids_by_type[t] = is.alerts_by_type[t];
        }
        st.ids_seen = 1;
        if (best != 0) {
            st.security_until_ns = now + SECURITY_LAMP_S * ZGW_NS_PER_SEC;
            snprintf(st.last_alert, sizeof(st.last_alert), "%s", zgw_alert_name(best));
        }
    }
    int quarantined = gw_ok && speed_quarantined(&gs);

    pthread_mutex_lock(&in.lock);
    /* 1. Which speed may be shown? */
    double speed = 0;
    const char *src = NULL;
    if (fresh(in.ecm_ts, now, SPEED_FRESH_MS) && !quarantined) {
        speed = in.ecm_speed;
        src = "ecm";
    } else if (fresh(in.wheel_ts, now, SPEED_FRESH_MS)) {
        speed = in.wheel_speed; /* redundant source from the ESC */
        src = "wheels";
    }
    int vcu_ok = fresh(in.vcu_ts, now, 300);
    int tpms_ok = fresh(in.tpms_ts, now, 1500);
    int engine_ok = fresh(in.engine_ts, now, 300);
    int brake_ok = fresh(in.brake_ts, now, 100);
    int ready = vcu_ok && in.ready;

    /* 2. Trip computer + odometer, from the trusted speed only. */
    if (ready && !st.was_ready) { /* a new drive starts when READY comes on */
        st.trip_start_ns = now;
        st.trip_km = st.trip_kwh = st.trip_moving_s = 0;
    }
    st.was_ready = ready;

    /* Seat belts: unknown counts as unbuckled. bit 0 driver, bit 1 passenger. */
    int srs_ok = fresh(in.srs_ts, now, 300);
    int unbelted = srs_ok ? (!in.belt_driver) | (in.pass_occupied && !in.belt_pass) << 1 : 1;
    int belt_level = 0;
    if (!ready || !unbelted) {
        st.belt_since_ns = 0;
    } else {
        if (st.belt_since_ns == 0 && src != NULL && speed >= BELT_SPEED_KMH) {
            st.belt_since_ns = now;
        }
        belt_level = st.belt_since_ns == 0 ? 1
                     : now - st.belt_since_ns < BELT_ESCALATE_S * ZGW_NS_PER_SEC ? 2 : 3;
    }
    /* Doors: only what the zone controller reports; no data, no claim. */
    int doors = fresh(in.door_ts, now, 300) ? in.doors : 0;
    int moving = src == NULL || speed >= DOOR_MOVING_KMH; /* unknown speed: assume moving */
    int door_level = doors == 0 ? 0 : moving ? 2 : 1;
    int chime = door_level == 2 || belt_level == 3 ? 2 : belt_level == 2 ? 1 : 0;
    int bcm_ok = fresh(in.bcm_ts, now, 300);
    int bcm_locked = in.locked, bcm_crash = in.bcm_crash, bcm_hazard = in.hazard;
    unsigned bcm_us = in.crash_us;
    if (bcm_ok && bcm_crash) {
        chime = 0; /* after a crash the cabin is for the emergency call */
    }
    if (src != NULL) {
        double km = speed * dt / 3600.0;
        st.odo_km += km;
        st.trip_km += km;
        if (speed > 1) {
            st.trip_moving_s += dt;
        }
    }
    if (vcu_ok) {
        st.trip_kwh += in.power_kw * dt / 3600.0; /* regeneration counts negative */
    }

    /* 3. JSON frame for the renderer. */
    jb(j, "{\"speed\":");
    if (src) {
        jb(j, "%.1f,\"speed_src\":\"%s\"", speed, src);
    } else {
        jb(j, "null,\"speed_src\":null");
    }
    jb(j, ",\"rpm\":%.0f", fresh(in.ecm_ts, now, SPEED_FRESH_MS) ? in.rpm : 0.0);
    if (vcu_ok) {
        jb(j, ",\"gear\":\"%s\",\"ready\":%d,\"mode\":\"%s\",\"soc\":%.1f,\"range_ev\":%d,"
              "\"range_fuel\":%d,\"power_kw\":%.0f,\"hybrid\":\"%s\"",
           GEARS[in.gear & 3], in.ready, fresh(in.mode_ts, now, 300) ? MODES[in.mode & 3] : "?",
           in.soc, in.range_ev, in.range_fuel,
           in.power_kw, HYBRID[in.hybrid & 3]);
    } else {
        jb(j, ",\"gear\":null,\"ready\":0,\"mode\":null,\"soc\":null,\"range_ev\":null,"
              "\"range_fuel\":null,\"power_kw\":null,\"hybrid\":null");
    }
    if (engine_ok) {
        jb(j, ",\"fuel\":%.0f,\"outside\":%.1f,\"coolant\":%.0f", in.fuel, in.outside, in.coolant);
    } else {
        jb(j, ",\"fuel\":null,\"outside\":null,\"coolant\":null");
    }
    int low = 0;
    if (tpms_ok) {
        jb(j, ",\"tpms\":{");
        for (int i = 0; i < 4; i++) {
            jb(j, "%s\"%s\":[%.2f,%d]", i ? "," : "", WHEEL[i], in.tyre_bar[i], in.tyre_c[i]);
            low |= (in.tyre_bar[i] < TPMS_LOW_BAR) << i;
        }
        jb(j, ",\"low\":%d}", low);
    } else {
        jb(j, ",\"tpms\":null");
    }
    int brake = brake_ok && in.brake_pedal;
    int abs_on = brake_ok && in.abs_active;
    int low_fuel = engine_ok && in.fuel < 10;
    int speed_fault = src == NULL || strcmp(src, "ecm") != 0;
    uint64_t e2e_rej = in.e2e_rejected, ctr_rej = in.ctr_rejected;
    pthread_mutex_unlock(&in.lock);

    double trip_s = st.trip_start_ns ? (double)(now - st.trip_start_ns) / 1e9 : 0;
    jb(j, ",\"odo_km\":%.1f,\"trip\":{\"duration_s\":%.0f,\"distance_km\":%.2f,\"avg_kmh\":",
       st.odo_km, trip_s, st.trip_km);
    if (st.trip_moving_s > 5) {
        jb(j, "%.1f", st.trip_km / (st.trip_moving_s / 3600.0));
    } else {
        jb(j, "null");
    }
    jb(j, ",\"kwh_100km\":");
    if (st.trip_km > 1.0) { /* shorter trips give meaningless figures */
        jb(j, "%.1f", st.trip_kwh / st.trip_km * 100.0);
    } else {
        jb(j, "null");
    }
    int security = now < st.security_until_ns;
    jb(j, "},\"lamps\":{\"ready\":%d,\"brake\":%d,\"abs\":%d,\"tpms\":%d,\"security\":%d,"
          "\"speed_fault\":%d,\"low_fuel\":%d,\"belt\":%d,\"door\":%d}",
       ready, brake, abs_on, low != 0, security, speed_fault, low_fuel, belt_level, door_level);
    jb(j, ",\"cabin\":{\"doors\":%d,\"unbelted\":%d,\"srs\":%d,\"chime\":%d", doors,
       ready ? unbelted : 0, srs_ok, chime);
    if (bcm_ok) {
        jb(j, ",\"locked\":%d,\"crash\":%d,\"hazard\":%d,\"crash_us\":%u}", bcm_locked,
           bcm_crash, bcm_hazard, bcm_us);
    } else {
        jb(j, ",\"locked\":null,\"crash\":null,\"hazard\":null,\"crash_us\":null}");
    }
    jb(j, ",\"trust\":{\"e2e_rejected\":%llu,\"counter_rejected\":%llu,\"quarantined\":%d,"
          "\"last_alert\":\"%s\"}",
       (unsigned long long)e2e_rej, (unsigned long long)ctr_rej, quarantined,
       security ? st.last_alert : "");
    if (gw_ok) {
        const struct zgw_lat_stats *s = &gs.lat[ZGW_DOMAIN_SAFETY];
        jb(j, ",\"gw\":{\"naive\":%u,\"safety_avg_us\":%.0f,\"miss\":%llu}", gs.naive_mode,
           s->count ? (double)s->sum_ns / (double)s->count / 1000.0 : 0.0,
           (unsigned long long)s->deadline_miss);
    } else {
        jb(j, ",\"gw\":null");
    }
    jb(j, "}");

    /* 4. Persist the odometer. */
    if (st.odo_km - st.odo_saved_km >= ODO_SAVE_M / 1000.0 ||
        (st.odo_km != st.odo_saved_km && now - st.odo_saved_ns > ODO_SAVE_S * ZGW_NS_PER_SEC)) {
        odo_save(now);
    }
}

int main(int argc, char **argv)
{
    const char *host = "192.168.122.1";
    int port = CLUSTER_PORT;
    int prio = 45;
    int opt;
    while ((opt = getopt(argc, argv, "H:P:p:o:h")) != -1) {
        switch (opt) {
        case 'H': host = optarg; break;
        case 'P': port = atoi(optarg); break;
        case 'p': prio = atoi(optarg); break;
        case 'o': odo_path = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-H host] [-P port] [-p prio] [-o odometer-file]\n",
                    argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    zgw_set_fifo_priority(prio);

    int fd = zgw_vcan_open(ZGW_BUS_CHASSIS, O_RDONLY); /* read-only: the cluster never sends */
    if (fd == -1) {
        fprintf(stderr, "cluster: /dev/vcan0: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in dst = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (sock == -1 || inet_pton(AF_INET, host, &dst.sin_addr) != 1) {
        fprintf(stderr, "cluster: bad host %s\n", host);
        return EXIT_FAILURE;
    }
    make_parent_dir(odo_path);
    odo_load();

    int chid = ChannelCreate(0);
    if (chid == -1 || zgw_start_tick_timer(chid, TICK_MS, prio) != 0) {
        perror("cluster: timer");
        return EXIT_FAILURE;
    }
    fd_body = zgw_vcan_open(ZGW_BUS_COMFORT, O_RDONLY);
    if (fd_body == -1) {
        fprintf(stderr, "cluster: /dev/vcan1: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    pthread_t tid;
    pthread_create(&tid, NULL, bus_thread, (void *)(intptr_t)fd);
    pthread_create(&tid, NULL, bus_thread, (void *)(intptr_t)fd_body);
    printf("zgw-cluster %s: -> %s:%d every %d ms (prio %d), odometer %.1f km (%s)\n", ZGW_VERSION,
           host, port, TICK_MS, prio, st.odo_km, odo_path);
    fflush(stdout);

    struct zgw_heartbeat hb;
    zgw_heartbeat_init(&hb);
    static struct jbuf j;
    uint64_t last = zgw_now_ns();
    struct _pulse pulse;
    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-cluster", ZGW_UID_CLUSTER);

    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1 ||
            pulse.code != ZGW_PULSE_TICK) {
            continue;
        }
        zgw_heartbeat_beat(&hb);
        uint64_t now = zgw_now_ns();
        double dt = (double)(now - last) / 1e9;
        last = now;
        if (dt > 1.0) {
            dt = 1.0; /* never integrate across a stall */
        }
        j.len = 0;
        tick(&j, now, dt);
        if (j.len < (int)sizeof(j.buf)) { /* never send truncated JSON */
            sendto(sock, j.buf, (size_t)j.len, 0, (struct sockaddr *)&dst, sizeof(dst));
        }
    }
}
