/*
 * zgw-hmi-bridge - the trust boundary between the head unit (Android) and the
 * vehicle network.
 *
 * In production cockpits the infotainment OS (Android) runs in its own VM or
 * SoC and reaches the vehicle only through a narrow network service owned by
 * the safety side.  This process is that service on QNX:
 *
 *   Android HMI  --TCP 29540, text lines-->  zgw-hmi-bridge  --CAN-->  vcan1 (comfort)
 *                <--STATE {json} 5 Hz-----                   <--------  vcan1
 *
 *  - Semantic commands only (HVAC / AUDIO with range checks).  The bridge, not
 *    the app, builds the CAN frames - a compromised app cannot choose ids.
 *  - RAW frames are accepted only for the two head-unit ids (0x310, 0x330);
 *    anything else is denied and reported to zgw-ids (alert type HMI).
 *  - Token-bucket rate limit per client; floods are denied and reported.
 *  - Least privilege: the bridge only opens the comfort bus.  Even with -P
 *    (permissive: allowlist off, for the defence-in-depth demo) a forged brake
 *    frame lands on vcan1, where the gateway firewall drops it.
 *  - Runs at FIFO 24 (below the comfort path, above runaway apps): HMI
 *    responsiveness can never cost the safety path a microsecond.
 *
 * Protocol (one command per line, replies start with OK / DENY / ERR):
 *   HELLO <name>                         -> OK HELLO zgw-hmi-bridge <ver>
 *   HVAC [temp=16..30] [fan=0..7] [ac=0|1] [recirc=0|1] [mode=0..3]
 *   AUDIO [vol=0..40] [mute=0|1] [comp=0|1] [src=0..7] [bass=-10..10] [treble=-10..10]
 *   DRIVE mode=eco|comfort|sport         -> request; the VCU decides (STATE drive)
 *   BODY [auto_lights=0|1] [drl=0|1] [welcome=0|1] [ambient=0..10]
 *        [auto_lock=0|1] [mirror_fold=0|1] [child_lock=0|1] [dimmer=1..10]
 *   MEDIA play|pause|toggle|next|prev|track=0..5 -> the audio ECU's player
 *   RAW <id>#<hex>                       -> only 310/330
 *   PING                                 -> PONG
 *   pushed: STATE {"speed":..,"hvac":{..},"audio":{..},"drive":{..},"gw":{..},"ids":{..},
 *                  "bridge":{..}}
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/socket.h>

#include "zgw/privilege.h"
#include "zgw/can.h"
#include "zgw/ipc.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

#define DEFAULT_PORT  29540
#define MAX_CLIENTS   4
#define LINE_MAX_LEN  256
#define STATE_MS      200 /* 5 Hz state push */
#define RATE_PER_SEC  10  /* sustained commands per second per client */
#define RATE_BURST    20

/* ---- Vehicle state, mirrored from the comfort bus ------------------------- */
static struct {
    pthread_mutex_t lock;
    double speed_kmh;
    uint64_t speed_ts;
    double cabin_c, target_c;
    int fan, ac, recirc, mode, compressor_w;
    int volume, mute, comp, source, effective, bass, treble;
    int track, playing, position_ds; /* media player, owned by the audio ECU */
    uint64_t hvac_ts, audio_ts;
    int drive_mode, drive_result, drive_count; /* VCU_DriveMode 0x234 */
    uint64_t drive_ts;
    int gear, ready, range_ev, range_fuel; /* VCU_Powertrain 0x230 */
    double soc;
    uint64_t vcu_ts;
    double tyre_bar[4]; /* TPMS_Status 0x240 */
    uint64_t tpms_ts;
    int body_lights, body_ambient, body_conv, doors_locked, dimmer; /* BCM_Status 0x350 */
    int crash, hazard, crash_us;
    uint64_t body_ts;
    /* current head-unit request (kept in sync with any other head unit, e.g.
     * the web dashboard, by watching 0x310/0x330 on the bus) */
    uint8_t hvac_req[2];
    uint8_t audio_req[4];
    uint8_t body_req[4];
} veh = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .hvac_req = {44, 3 | 1 << 4},  /* 22.0 C, fan 3, A/C on */
    .audio_req = {12 | 1 << 7, 1}, /* volume 12, speed comp, source 1 */
    .body_req = {0x07, 6, 0x01, 8}, /* lights on auto, ambient 6, auto-lock, dimmer 8 */
};

static struct {
    pthread_mutex_t lock;
    uint64_t accepted, denied, rate_limited, clients_total;
    unsigned clients;
    char last_deny[64];
} bstat = {.lock = PTHREAD_MUTEX_INITIALIZER};

struct client {
    int sock;
    int used;
    pthread_mutex_t wlock;
    char name[32];
    double tokens;
    uint64_t tokens_ts;
};

static struct client clients[MAX_CLIENTS];
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;

static int bus_fd;
static int permissive;
static int ids_coid = -1, gw_coid = -1;
static pthread_mutex_t ids_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- Helpers ----------------------------------------------------------------- */

static void client_send(struct client *c, const char *fmt, ...)
{
    char buf[2304];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof(buf) - 2) {
        n = (int)sizeof(buf) - 2;
    }
    buf[n++] = '\n';
    pthread_mutex_lock(&c->wlock);
    if (c->sock >= 0 && send(c->sock, buf, (size_t)n, MSG_DONTWAIT) != n) {
        /* A client that does not read (full socket buffer) must never block the
         * state thread, which also sends our watchdog heartbeat: drop it. Its
         * reader thread sees the shutdown and cleans up. */
        shutdown(c->sock, SHUT_RDWR);
    }
    pthread_mutex_unlock(&c->wlock);
}

/* Report a blocked command to the IDS (synchronous QNX message; the IDS serves
 * it at this thread's priority). */
static void report(uint32_t id, const char *fmt, ...)
{
    struct zgw_msg_ids_report r;
    memset(&r, 0, sizeof(r));
    r.hdr.type = ZGW_MSG_IDS_REPORT;
    r.type = ZGW_ALERT_HMI;
    r.id = id;
    r.bus = ZGW_BUS_COMFORT;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.text, sizeof(r.text), fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&bstat.lock);
    bstat.denied++;
    snprintf(bstat.last_deny, sizeof(bstat.last_deny), "%s", r.text);
    pthread_mutex_unlock(&bstat.lock);

    pthread_mutex_lock(&ids_lock);
    if (zgw_request(&ids_coid, ZGW_IDS_NAME, &r, sizeof(r), NULL, 0) != 0) {
        fprintf(stderr, "hmi-bridge: IDS report failed: %s\n", strerror(errno));
    }
    pthread_mutex_unlock(&ids_lock);
    printf("DENY: %s\n", r.text);
    fflush(stdout);
}

static int send_frame(uint32_t id, const uint8_t *data, unsigned dlc)
{
    struct zgw_can_frame f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.dlc = (uint8_t)dlc;
    memcpy(f.data, data, dlc);
    if (write(bus_fd, &f, sizeof(f)) != (ssize_t)sizeof(f)) {
        return -1;
    }
    pthread_mutex_lock(&bstat.lock);
    bstat.accepted++;
    pthread_mutex_unlock(&bstat.lock);
    return 0;
}

/* Parse "key=value" with an integer range.  Returns 1 if key matched. */
static int kv_int(const char *tok, const char *key, int lo, int hi, int *out, int *err)
{
    size_t kl = strlen(key);
    if (strncmp(tok, key, kl) != 0 || tok[kl] != '=') {
        return 0;
    }
    char *end;
    long v = strtol(tok + kl + 1, &end, 10);
    if (*end != '\0' || v < lo || v > hi) {
        *err = 1;
    } else {
        *out = (int)v;
    }
    return 1;
}

/* ---- Commands ------------------------------------------------------------------ */

static void cmd_hvac(struct client *c, char *args)
{
    pthread_mutex_lock(&veh.lock);
    int half = veh.hvac_req[0];
    int fan = veh.hvac_req[1] & 0x0F, ac = veh.hvac_req[1] >> 4 & 1;
    int recirc = veh.hvac_req[1] >> 5 & 1, mode = veh.hvac_req[1] >> 6 & 3;
    pthread_mutex_unlock(&veh.lock);

    int err = 0;
    char *save, *tok;
    for (tok = strtok_r(args, " ", &save); tok != NULL; tok = strtok_r(NULL, " ", &save)) {
        if (strncmp(tok, "temp=", 5) == 0) {
            char *end;
            double t = strtod(tok + 5, &end);
            if (*end != '\0' || !isfinite(t) || t < 16.0 || t > 30.0) {
                err = 1;
            } else {
                half = (int)(t * 2 + 0.5);
            }
        } else if (!kv_int(tok, "fan", 0, 7, &fan, &err) && !kv_int(tok, "ac", 0, 1, &ac, &err) &&
                   !kv_int(tok, "recirc", 0, 1, &recirc, &err) &&
                   !kv_int(tok, "mode", 0, 3, &mode, &err)) {
            err = 1;
        }
        if (err) {
            client_send(c, "ERR HVAC bad argument '%s'", tok);
            return;
        }
    }
    uint8_t d[2] = {(uint8_t)half, (uint8_t)(fan | ac << 4 | recirc << 5 | mode << 6)};
    pthread_mutex_lock(&veh.lock);
    memcpy(veh.hvac_req, d, sizeof(d));
    pthread_mutex_unlock(&veh.lock);
    if (send_frame(0x310, d, 2) != 0) {
        client_send(c, "ERR HVAC bus write failed");
        return;
    }
    client_send(c, "OK HVAC temp=%.1f fan=%d ac=%d recirc=%d mode=%d", half / 2.0, fan, ac,
                recirc, mode);
}

static void cmd_audio(struct client *c, char *args)
{
    pthread_mutex_lock(&veh.lock);
    int vol = veh.audio_req[0] & 0x3F, mute = veh.audio_req[0] >> 6 & 1;
    int comp = veh.audio_req[0] >> 7 & 1, src = veh.audio_req[1] & 7;
    int bass = (int8_t)veh.audio_req[2], treble = (int8_t)veh.audio_req[3];
    pthread_mutex_unlock(&veh.lock);

    int err = 0;
    char *save, *tok;
    for (tok = strtok_r(args, " ", &save); tok != NULL; tok = strtok_r(NULL, " ", &save)) {
        if (!kv_int(tok, "vol", 0, 40, &vol, &err) && !kv_int(tok, "mute", 0, 1, &mute, &err) &&
            !kv_int(tok, "comp", 0, 1, &comp, &err) && !kv_int(tok, "src", 0, 7, &src, &err) &&
            !kv_int(tok, "bass", -10, 10, &bass, &err) &&
            !kv_int(tok, "treble", -10, 10, &treble, &err)) {
            err = 1;
        }
        if (err) {
            client_send(c, "ERR AUDIO bad argument '%s'", tok);
            return;
        }
    }
    uint8_t d[4] = {(uint8_t)(vol | mute << 6 | comp << 7), (uint8_t)src, (uint8_t)(int8_t)bass,
                    (uint8_t)(int8_t)treble};
    pthread_mutex_lock(&veh.lock);
    memcpy(veh.audio_req, d, sizeof(d));
    pthread_mutex_unlock(&veh.lock);
    if (send_frame(0x330, d, 4) != 0) {
        client_send(c, "ERR AUDIO bus write failed");
        return;
    }
    client_send(c, "OK AUDIO vol=%d mute=%d comp=%d src=%d bass=%d treble=%d", vol, mute, comp,
                src, bass, treble);
}

/* Body settings (lighting, locks) for the BCM on the comfort bus. */
static void cmd_body(struct client *c, char *args)
{
    pthread_mutex_lock(&veh.lock);
    int al = veh.body_req[0] & 1, drl = veh.body_req[0] >> 1 & 1, wel = veh.body_req[0] >> 2 & 1;
    int amb = veh.body_req[1];
    int lock = veh.body_req[2] & 1, fold = veh.body_req[2] >> 1 & 1;
    int child = veh.body_req[2] >> 2 & 1, dim = veh.body_req[3];
    pthread_mutex_unlock(&veh.lock);

    int err = 0;
    char *save, *tok;
    for (tok = strtok_r(args, " ", &save); tok != NULL; tok = strtok_r(NULL, " ", &save)) {
        if (!kv_int(tok, "auto_lights", 0, 1, &al, &err) && !kv_int(tok, "drl", 0, 1, &drl, &err) &&
            !kv_int(tok, "welcome", 0, 1, &wel, &err) &&
            !kv_int(tok, "ambient", 0, 10, &amb, &err) &&
            !kv_int(tok, "auto_lock", 0, 1, &lock, &err) &&
            !kv_int(tok, "mirror_fold", 0, 1, &fold, &err) &&
            !kv_int(tok, "child_lock", 0, 1, &child, &err) &&
            !kv_int(tok, "dimmer", 1, 10, &dim, &err)) {
            err = 1;
        }
        if (err) {
            client_send(c, "ERR BODY bad argument '%s'", tok);
            return;
        }
    }
    uint8_t d[4] = {(uint8_t)(al | drl << 1 | wel << 2), (uint8_t)amb,
                    (uint8_t)(lock | fold << 1 | child << 2), (uint8_t)dim};
    pthread_mutex_lock(&veh.lock);
    memcpy(veh.body_req, d, sizeof(d));
    pthread_mutex_unlock(&veh.lock);
    if (send_frame(0x360, d, 4) != 0) {
        client_send(c, "ERR BODY bus write failed");
        return;
    }
    client_send(c, "OK BODY auto_lights=%d drl=%d welcome=%d ambient=%d auto_lock=%d "
                   "mirror_fold=%d child_lock=%d dimmer=%d", al, drl, wel, amb, lock, fold, child,
                dim);
}

/* The media player lives in the audio ECU; the head unit sends commands and
 * shows the track and position the ECU reports in AUDIO_Status. */
static void cmd_media(struct client *c, char *args)
{
    static const char *const names[] = {"play", "pause", "toggle", "next", "prev"};
    uint8_t d[2] = {0, 0};
    int track = -1, err = 0;
    char *save, *tok = strtok_r(args, " ", &save);
    if (tok != NULL && strtok_r(NULL, " ", &save) == NULL) {
        for (int i = 0; i < 5; i++) {
            if (strcmp(tok, names[i]) == 0) {
                d[0] = (uint8_t)(i + 1);
            }
        }
        if (d[0] == 0 && kv_int(tok, "track", 0, 5, &track, &err) && !err) {
            d[0] = 6;
            d[1] = (uint8_t)track;
        }
    }
    if (d[0] == 0) {
        client_send(c, "ERR MEDIA expected play|pause|toggle|next|prev|track=0..5");
        return;
    }
    if (send_frame(0x370, d, 2) != 0) {
        client_send(c, "ERR MEDIA bus write failed");
        return;
    }
    client_send(c, "OK MEDIA %s", tok);
}

/* Drive mode is a powertrain function: the head unit may only *request* it.
 * The request (0x340) crosses to the chassis bus through the gateway's request
 * route, and the VCU accepts or refuses it - the answer comes back in STATE. */
static void cmd_drive(struct client *c, char *args)
{
    static const char *const names[] = {"eco", "comfort", "sport"};
    int mode = -1;
    char *save, *tok;
    for (tok = strtok_r(args, " ", &save); tok != NULL; tok = strtok_r(NULL, " ", &save)) {
        if (strncmp(tok, "mode=", 5) != 0) {
            mode = -2;
            break;
        }
        for (int i = 0; i < 3; i++) {
            if (strcmp(tok + 5, names[i]) == 0) {
                mode = i;
            }
        }
        if (mode < 0) {
            mode = -2;
            break;
        }
    }
    if (mode < 0) {
        client_send(c, "ERR DRIVE expected mode=eco|comfort|sport");
        return;
    }
    uint8_t d[1] = {(uint8_t)mode};
    if (send_frame(0x340, d, 1) != 0) {
        client_send(c, "ERR DRIVE bus write failed");
        return;
    }
    client_send(c, "OK DRIVE requested %s", names[mode]);
}

static void cmd_raw(struct client *c, char *args)
{
    struct zgw_can_frame f;
    while (*args == ' ') {
        args++;
    }
    if (zgw_parse_frame(args, &f) != 0) {
        client_send(c, "ERR RAW syntax, expected <id>#<hex>");
        return;
    }
    uint32_t id = zgw_can_id(&f);
    int allowed = (f.id & ZGW_CAN_EFF_FLAG) == 0 && (id == 0x310 || id == 0x330);
    if (!allowed && !permissive) {
        client_send(c, "DENY RAW 0x%03X not allowed for the head unit", id);
        report(id, "%s: raw 0x%03X blocked", c->name, id);
        return;
    }
    if (write(bus_fd, &f, sizeof(f)) != (ssize_t)sizeof(f)) {
        client_send(c, "ERR RAW bus write failed");
        return;
    }
    pthread_mutex_lock(&bstat.lock);
    bstat.accepted++;
    pthread_mutex_unlock(&bstat.lock);
    client_send(c, "OK RAW 0x%03X%s", id, allowed ? "" : " (permissive mode)");
}

/* Token bucket: returns 1 if the command may run. */
static int rate_ok(struct client *c)
{
    uint64_t now = zgw_now_ns();
    c->tokens += (double)(now - c->tokens_ts) / ZGW_NS_PER_SEC * RATE_PER_SEC;
    c->tokens_ts = now;
    if (c->tokens > RATE_BURST) {
        c->tokens = RATE_BURST;
    }
    if (c->tokens < 1.0) {
        return 0;
    }
    c->tokens -= 1.0;
    return 1;
}

static void handle_line(struct client *c, char *line)
{
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) {
        line[--n] = '\0';
    }
    if (n == 0) {
        return;
    }
    char *args = strchr(line, ' ');
    if (args != NULL) {
        *args++ = '\0';
    } else {
        args = line + n;
    }

    if (strcmp(line, "PING") == 0) {
        client_send(c, "PONG");
        return;
    }
    if (strcmp(line, "HELLO") == 0) {
        snprintf(c->name, sizeof(c->name), "%.31s", *args ? args : "hmi");
        for (char *q = c->name; *q; q++) { /* the name ends up in logs and JSON */
            if (*q < 0x20 || *q > 0x7e || strchr("\"\\<>&'", *q) != NULL) {
                *q = '_';
            }
        }
        client_send(c, "OK HELLO zgw-hmi-bridge %s%s", ZGW_VERSION,
                    permissive ? " permissive" : "");
        printf("client '%s' identified\n", c->name);
        fflush(stdout);
        return;
    }
    if (!rate_ok(c)) {
        pthread_mutex_lock(&bstat.lock);
        bstat.rate_limited++;
        pthread_mutex_unlock(&bstat.lock);
        client_send(c, "DENY RATE more than %d commands/s", RATE_PER_SEC);
        report(0, "%s: command flood (rate limit)", c->name);
        return;
    }
    if (strcmp(line, "HVAC") == 0) {
        cmd_hvac(c, args);
    } else if (strcmp(line, "AUDIO") == 0) {
        cmd_audio(c, args);
    } else if (strcmp(line, "DRIVE") == 0) {
        cmd_drive(c, args);
    } else if (strcmp(line, "BODY") == 0) {
        cmd_body(c, args);
    } else if (strcmp(line, "MEDIA") == 0) {
        cmd_media(c, args);
    } else if (strcmp(line, "RAW") == 0) {
        cmd_raw(c, args);
    } else {
        client_send(c, "ERR unknown command '%.32s'", line);
    }
}

/* ---- Threads -------------------------------------------------------------------- */

static void *client_thread(void *arg)
{
    struct client *c = arg;
    zgw_name_thread("hmi-client");
    char buf[LINE_MAX_LEN + 1];
    size_t len = 0;

    for (;;) {
        ssize_t n = recv(c->sock, buf + len, LINE_MAX_LEN - len, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        len += (size_t)n;
        char *start = buf, *nl;
        while ((nl = memchr(start, '\n', len - (size_t)(start - buf))) != NULL) {
            *nl = '\0';
            handle_line(c, start);
            start = nl + 1;
        }
        len -= (size_t)(start - buf);
        memmove(buf, start, len);
        if (len == LINE_MAX_LEN) { /* over-long line: protocol violation */
            client_send(c, "ERR line too long");
            report(0, "%s: over-long line", c->name);
            break;
        }
    }

    printf("client '%s' disconnected\n", c->name);
    fflush(stdout);
    pthread_mutex_lock(&c->wlock);
    close(c->sock);
    c->sock = -1;
    pthread_mutex_unlock(&c->wlock);
    pthread_mutex_lock(&clients_lock);
    c->used = 0;
    bstat.clients--;
    pthread_mutex_unlock(&clients_lock);
    return NULL;
}

static void *bus_thread(void *arg)
{
    (void)arg;
    zgw_name_thread("hmi-bus-rx");
    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(bus_fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("hmi-bridge: read");
            exit(EXIT_FAILURE);
        }
        uint64_t now = zgw_now_ns();
        pthread_mutex_lock(&veh.lock);
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            const uint8_t *d = frames[i].data;
            switch (zgw_can_id(&frames[i])) {
            case 0x200:
                veh.speed_kmh = (d[0] | d[1] << 8) * 0.01;
                veh.speed_ts = now;
                break;
            case 0x300:
                veh.cabin_c = d[0] * 0.5 - 10;
                veh.target_c = d[1] * 0.5;
                veh.fan = d[2] & 0x0F;
                veh.ac = d[2] >> 4 & 1;
                veh.recirc = d[2] >> 5 & 1;
                veh.mode = d[2] >> 6 & 3;
                veh.compressor_w = d[3] * 25;
                veh.hvac_ts = now;
                break;
            case 0x320:
                veh.volume = d[0] & 0x3F;
                veh.mute = d[0] >> 6 & 1;
                veh.comp = d[0] >> 7 & 1;
                veh.source = d[1] & 7;
                veh.effective = d[2];
                veh.bass = (int8_t)d[3];
                veh.treble = (int8_t)d[4];
                veh.track = d[5] & 0x0F;
                veh.playing = d[5] >> 7 & 1;
                veh.position_ds = d[6] | d[7] << 8;
                veh.audio_ts = now;
                break;
            case 0x230: /* VCU_Powertrain, forwarded by the gateway */
                veh.gear = d[0] & 7;
                veh.ready = d[0] >> 3 & 1;
                veh.soc = d[1] * 0.5;
                veh.range_ev = d[2] | (d[3] & 0x03) << 8;
                veh.range_fuel = d[3] >> 2 | (d[4] & 0x0F) << 6;
                veh.vcu_ts = now;
                break;
            case 0x240: /* TPMS_Status, forwarded by the gateway */
                for (int w = 0; w < 4; w++) {
                    veh.tyre_bar[w] = d[w] * 0.02;
                }
                veh.tpms_ts = now;
                break;
            case 0x234: /* VCU_DriveMode, forwarded by the gateway */
                veh.drive_mode = d[0] & 3;
                veh.drive_result = d[0] >> 4 & 0x0F;
                veh.drive_count = d[1];
                veh.drive_ts = now;
                break;
            case 0x350: /* BCM_Status */
                veh.body_lights = d[0] & 7;
                veh.body_ambient = d[1];
                veh.body_conv = d[2] & 7;
                veh.doors_locked = d[3] & 1;
                veh.dimmer = d[4];
                veh.crash = d[5] & 1;
                veh.hazard = d[5] >> 1 & 1;
                veh.crash_us = d[6] | d[7] << 8;
                veh.body_ts = now;
                break;
            case 0x360:
                memcpy(veh.body_req, d, sizeof(veh.body_req));
                break;
            case 0x310: /* another head unit changed the request */
                memcpy(veh.hvac_req, d, sizeof(veh.hvac_req));
                break;
            case 0x330:
                memcpy(veh.audio_req, d, sizeof(veh.audio_req));
                break;
            default:
                break;
            }
        }
        pthread_mutex_unlock(&veh.lock);
    }
    return NULL;
}

/* Build and push the STATE line to every client; called on the timer pulse. */
static void push_state(void)
{
    char js[2048];
    int n = 0;
    uint64_t now = zgw_now_ns();
#define J(...) n += snprintf(js + n, n < (int)sizeof(js) ? sizeof(js) - (size_t)n : 0, __VA_ARGS__)

    pthread_mutex_lock(&veh.lock);
    int speed_ok = now - veh.speed_ts < 500 * ZGW_NS_PER_MS;
    int hvac_ok = now - veh.hvac_ts < 500 * ZGW_NS_PER_MS;
    int audio_ok = now - veh.audio_ts < 500 * ZGW_NS_PER_MS;
    J("{\"speed\":");
    if (speed_ok) {
        J("%.1f", veh.speed_kmh);
    } else {
        J("null");
    }
    J(",\"hvac\":");
    if (hvac_ok) {
        J("{\"cabin\":%.1f,\"target\":%.1f,\"fan\":%d,\"ac\":%d,\"recirc\":%d,\"mode\":%d,"
          "\"comp_w\":%d}",
          veh.cabin_c, veh.target_c, veh.fan, veh.ac, veh.recirc, veh.mode, veh.compressor_w);
    } else {
        J("null");
    }
    J(",\"audio\":");
    if (audio_ok) {
        J("{\"vol\":%d,\"mute\":%d,\"comp\":%d,\"src\":%d,\"eff\":%d,\"bass\":%d,\"treble\":%d,"
          "\"track\":%d,\"playing\":%d,\"pos\":%.1f}",
          veh.volume, veh.mute, veh.comp, veh.source, veh.effective, veh.bass, veh.treble,
          veh.track, veh.playing, veh.position_ds / 10.0);
    } else {
        J("null");
    }
    J(",\"drive\":");
    if (now - veh.drive_ts < 500 * ZGW_NS_PER_MS) {
        J("{\"mode\":%d,\"result\":%d,\"count\":%d}", veh.drive_mode, veh.drive_result,
          veh.drive_count);
    } else {
        J("null");
    }
    J(",\"vehicle\":");
    if (now - veh.vcu_ts < 500 * ZGW_NS_PER_MS) {
        J("{\"gear\":\"%c\",\"ready\":%d,\"soc\":%.1f,\"range_ev\":%d,\"range_fuel\":%d}",
          veh.gear <= 3 ? "PRND"[veh.gear] : '?', veh.ready, veh.soc, veh.range_ev, veh.range_fuel);
    } else {
        J("null");
    }
    J(",\"tpms\":");
    if (now - veh.tpms_ts < 1500 * ZGW_NS_PER_MS) {
        J("[%.2f,%.2f,%.2f,%.2f]", veh.tyre_bar[0], veh.tyre_bar[1], veh.tyre_bar[2],
          veh.tyre_bar[3]);
    } else {
        J("null");
    }
    J(",\"body\":");
    if (now - veh.body_ts < 500 * ZGW_NS_PER_MS) {
        J("{\"auto_lights\":%d,\"drl\":%d,\"welcome\":%d,\"ambient\":%d,\"auto_lock\":%d,"
          "\"mirror_fold\":%d,\"child_lock\":%d,\"locked\":%d,\"dimmer\":%d,"
          "\"crash\":%d,\"hazard\":%d,\"crash_us\":%d}",
          veh.body_lights & 1, veh.body_lights >> 1 & 1, veh.body_lights >> 2 & 1,
          veh.body_ambient, veh.body_conv & 1, veh.body_conv >> 1 & 1, veh.body_conv >> 2 & 1,
          veh.doors_locked, veh.dimmer, veh.crash, veh.hazard, veh.crash_us);
    } else {
        J("null");
    }
    pthread_mutex_unlock(&veh.lock);

    /* Gateway + IDS health, via QNX message passing (served at our priority). */
    struct zgw_msg_hdr greq = {.type = ZGW_MSG_GW_GET_STATS};
    struct zgw_gw_stats gs;
    if (zgw_request(&gw_coid, ZGW_GATEWAY_NAME, &greq, sizeof(greq), &gs, sizeof(gs)) == 0) {
        const struct zgw_lat_stats *s = &gs.lat[ZGW_DOMAIN_SAFETY];
        J(",\"gw\":{\"safety_avg_us\":%.1f,\"safety_max_us\":%.1f,\"miss\":%llu,"
          "\"quarantined\":%u,\"firewall_drops\":%llu}",
          s->count ? (double)s->sum_ns / (double)s->count / 1000.0 : 0.0,
          s->count ? (double)s->max_ns / 1000.0 : 0.0, (unsigned long long)s->deadline_miss,
          gs.quarantine_count, (unsigned long long)gs.dropped_firewall);
    } else {
        J(",\"gw\":null");
    }
    struct zgw_msg_hdr ireq = {.type = ZGW_MSG_IDS_GET_STATS};
    struct zgw_ids_stats is;
    pthread_mutex_lock(&ids_lock);
    int ids_rc = zgw_request(&ids_coid, ZGW_IDS_NAME, &ireq, sizeof(ireq), &is, sizeof(is));
    pthread_mutex_unlock(&ids_lock);
    if (ids_rc == 0) {
        J(",\"ids\":{\"alerts\":%llu,\"hmi\":%llu,\"learning\":%u}",
          (unsigned long long)is.alerts_total,
          (unsigned long long)is.alerts_by_type[ZGW_ALERT_HMI], is.learning);
    } else {
        J(",\"ids\":null");
    }

    pthread_mutex_lock(&bstat.lock);
    char deny[64];
    size_t k = 0;
    for (const char *p = bstat.last_deny; *p && k < sizeof(deny) - 1; p++) {
        /* keep JSON valid and on one line */
        deny[k++] = (*p == '"' || *p == '\\') ? '\'' : (*p < 0x20 || *p > 0x7e) ? ' ' : *p;
    }
    deny[k] = '\0';
    J(",\"bridge\":{\"accepted\":%llu,\"denied\":%llu,\"rate_limited\":%llu,\"clients\":%u,"
      "\"permissive\":%d,\"last_deny\":\"%s\"}}",
      (unsigned long long)bstat.accepted, (unsigned long long)bstat.denied,
      (unsigned long long)bstat.rate_limited, bstat.clients, permissive, deny);
    pthread_mutex_unlock(&bstat.lock);
#undef J
    if (n >= (int)sizeof(js)) {
        return; /* never send truncated JSON */
    }

    pthread_mutex_lock(&clients_lock);
    for (unsigned i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].used) {
            client_send(&clients[i], "STATE %s", js);
        }
    }
    pthread_mutex_unlock(&clients_lock);
}

static void *state_thread(void *arg)
{
    int chid = (int)(intptr_t)arg;
    zgw_name_thread("hmi-state");
    struct zgw_heartbeat hb;
    zgw_heartbeat_init(&hb);
    struct _pulse pulse;
    unsigned ticks = 0;
    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("hmi-bridge: MsgReceivePulse");
            exit(EXIT_FAILURE);
        }
        if (pulse.code != ZGW_PULSE_TICK) {
            continue;
        }
        zgw_heartbeat_beat(&hb);
        if (++ticks % (STATE_MS / ZGW_HEARTBEAT_MS) == 0) {
            push_state();
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int prio = 24;
    int port = DEFAULT_PORT;
    int opt;
    while ((opt = getopt(argc, argv, "p:l:Ph")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'l': port = atoi(optarg); break;
        case 'P': permissive = 1; break;
        default:
            fprintf(stderr,
                    "usage: %s [-p prio] [-l port] [-P]\n"
                    "  -P  permissive: allow any RAW id (defence-in-depth demo)\n",
                    argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    zgw_set_fifo_priority(prio);

    bus_fd = zgw_vcan_open(ZGW_BUS_COMFORT, O_RDWR);
    if (bus_fd == -1) {
        fprintf(stderr, "hmi-bridge: /dev/vcan1: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    int lsock = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_port = htons((uint16_t)port),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (lsock == -1 || bind(lsock, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(lsock, 4) != 0) {
        perror("hmi-bridge: listen");
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(0);
    if (chid == -1 || zgw_start_tick_timer(chid, ZGW_HEARTBEAT_MS, prio) != 0) {
        perror("hmi-bridge: timer");
        return EXIT_FAILURE;
    }
    for (unsigned i = 0; i < MAX_CLIENTS; i++) {
        clients[i].sock = -1;
        pthread_mutex_init(&clients[i].wlock, NULL);
    }
    pthread_t tid;
    pthread_create(&tid, NULL, bus_thread, NULL);
    pthread_create(&tid, NULL, state_thread, (void *)(intptr_t)chid);

    printf("zgw-hmi-bridge %s: head-unit gateway on TCP %d (prio %d, %s)\n", ZGW_VERSION, port,
           prio, permissive ? "PERMISSIVE" : "allowlist enforced");
    fflush(stdout);

    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-hmi-bridge", ZGW_UID_HMI);

    /* Sandbox self-check: Android's door must not reach the safety bus, not
     * even read-only. If it can, something is wrong - refuse to run. */
    int probe = zgw_vcan_open(ZGW_BUS_CHASSIS, O_RDONLY);
    if (probe != -1) {
        fprintf(stderr, "hmi-bridge: SANDBOX BROKEN - /dev/vcan0 is open to us, refusing to run\n");
        return EXIT_FAILURE;
    }
    printf("hmi-bridge: sandbox check: open /dev/vcan0 -> %s (as designed)\n", strerror(errno));
    fflush(stdout);

    for (;;) {
        int s = accept(lsock, NULL, NULL);
        if (s < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("hmi-bridge: accept");
            continue;
        }
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        struct client *c = NULL;
        pthread_mutex_lock(&clients_lock);
        for (unsigned i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].used) {
                c = &clients[i];
                c->used = 1;
                c->sock = s;
                snprintf(c->name, sizeof(c->name), "hmi%u", i);
                c->tokens = RATE_BURST;
                c->tokens_ts = zgw_now_ns();
                bstat.clients++;
                bstat.clients_total++;
                break;
            }
        }
        pthread_mutex_unlock(&clients_lock);
        if (c == NULL) {
            static const char busy[] = "ERR too many clients\n";
            (void)send(s, busy, sizeof(busy) - 1, 0);
            close(s);
            continue;
        }
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, client_thread, c) != 0) {
            pthread_mutex_lock(&clients_lock);
            close(s);
            c->sock = -1;
            c->used = 0;
            bstat.clients--;
            pthread_mutex_unlock(&clients_lock);
        }
        pthread_attr_destroy(&attr);
    }
}
