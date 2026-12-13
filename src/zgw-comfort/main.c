/*
 * zgw-comfort - simulated ECUs: HVAC, audio amplifier and body controller
 * (BCM) on the comfort bus, and the drive-mode function of the VCU on the
 * chassis bus.
 *
 * Lives on the comfort bus (vcan1) like real body ECUs:
 *   receives  HU_HvacRequest  0x310   from the head unit (dashboard)
 *             HU_AudioRequest 0x330   from the head unit
 *             HU_BodyRequest  0x360   from the head unit (lighting, locks)
 *             HU_MediaRequest 0x370   from the head unit (play, pause, next, track)
 *             ECM_Vehicle     0x200   vehicle speed, forwarded by the gateway
 *             ECM_Engine      0x210   outside temperature, forwarded by the gateway
 *             SRS_Crash       0x050   airbag unit crash signal, forwarded by the
 *                                     gateway's safety path (E2E protected)
 *             ZCU_DoorStatus  0x260   door switches, forwarded by the gateway
 *   sends     HVAC_Status     0x300   every 100 ms
 *             AUDIO_Status    0x320   every 100 ms
 *             BCM_Status      0x350   every 100 ms
 *
 * The BCM keeps the convenience settings (automatic headlights, daytime
 * running lights, welcome light, ambient light level, auto-lock, mirror
 * folding, child lock, display dimmer) and acts on them: with auto-lock the doors lock above
 * 15 km/h and unlock when the driver shifts into P. Walk-away lock: READY
 * off, in P, every door closed for 3 s -> locked. READY on unlocks.
 *
 * Post-crash response (BCM): when the airbag unit reports a crash, unlock
 * every door, switch the hazard lights on and mute the audio (room for the
 * emergency call). The crash signal is checked by this receiver before it
 * acts (end-to-end): valid checksum, alive counter advancing by exactly one,
 * crash set in 2 consecutive frames, and plausibility - the car must be in
 * use: READY on, or moving (> 5 km/h) within the last 2 s. A "crash" reported
 * for a parked car (READY off, standing) is how a thief would try to open it:
 * it is refused, the doors stay locked, and the BCM reports a PLAUSIBILITY
 * alert to the IDS.
 * The state is latched until the next key cycle (READY off -> on).
 * Response time - from the first crash frame on the chassis bus to the
 * unlock command on the comfort bus - is measured and reported in
 * BCM_Status. The chassis copy of 0x050 is used ONLY as that timestamp;
 * the decision uses the copy the gateway forwarded, and a crash that never
 * appeared on the chassis bus (written straight onto the comfort bus) is
 * ignored. "Moving" for the plausibility check comes from E2E-valid speed
 * frames on the chassis bus only.
 *
 * The audio ECU also owns the media player: track, play/pause and position
 * live here and are reported in AUDIO_Status, the head unit only sends
 * commands and draws what the ECU reports.
 *
 * The HVAC model moves the cabin temperature towards the set point depending
 * on fan level, A/C and outside temperature; the amplifier raises the volume
 * with vehicle speed (speed-compensated volume).  If the gateway quarantines
 * the speed message, compensation falls back to 0 after a timeout - a safe
 * degraded mode instead of trusting stale or spoofed data.
 *
 * VCU drive-mode function (chassis bus, vcan0):
 *   receives  HU_DriveModeRequest 0x340  forwarded by the gateway's request route
 *             VCU_Powertrain      0x230  READY, battery SOC
 *             ESC_Brake           0x100  ABS active
 *   sends     VCU_DriveMode       0x234  every 100 ms: active mode, result of the
 *                                        last request, request counter
 * The VCU has the last word: a request is refused when the vehicle is not
 * READY, Sport is refused below 15 % battery, and no change is made while ABS
 * is braking.  The head unit only ever *asks*.
 *
 * Timing: a QNX timer delivers a pulse every 100 ms to this process's channel
 * (timer_create + SIGEV_PULSE), the classic QNX periodic-task pattern.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "zgw/privilege.h"
#include "zgw/can.h"
#include "zgw/ipc.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

#define TICK_MS          100
#define SPEED_TIMEOUT_MS 500
#define CRASH_DEBOUNCE   2    /* consecutive crash frames before acting     */
#define MOVING_KMH       5.0  /* "moving" for crash plausibility            */
#define MOVING_HOLD_NS   (2 * ZGW_NS_PER_SEC)
#define WALKAWAY_NS      (3 * ZGW_NS_PER_SEC)

static struct {
    pthread_mutex_t lock;
    /* HVAC */
    double cabin_c, target_c, outside_c;
    int fan, ac, recirc, mode;
    double compressor_w;
    /* audio */
    int volume, mute, speed_comp, source, bass, treble;
    int track, playing, position_ds; /* media player, position in 0.1 s */
    /* inputs from the chassis domain */
    double speed_kmh;
    uint64_t speed_ts;
    /* VCU drive mode */
    int drive_mode, drive_result, drive_count;
    int ready, abs_active, gear;
    double soc;
    /* BCM */
    int lights, ambient, convenience; /* bit fields as in BCM_Status */
    int dimmer;                       /* display illumination 1..10 */
    int doors_locked;
    int doors_open;                 /* ZCU_DoorStatus bits                     */
    uint64_t walkaway_since;
    int prev_gear, prev_ready;
    /* BCM post-crash response */
    int crash_active, hazard;
    unsigned crash_us;              /* first crash frame -> unlock sent, us     */
    int crash_ctr, crash_debounce;  /* last alive counter, consecutive frames   */
    uint64_t crash_first_ts;        /* chassis-bus ingress of the first frame   */
    uint64_t crash_last_ts;         /* ... and of the latest crash frame        */
    unsigned crash_proc_us;         /* confirming frame -> unlock sent, us      */
    unsigned refused[3];            /* bad checksum, out of sequence, parked    */
    uint64_t moving_until_ns;       /* speed > MOVING_KMH seen until this time  */
} st = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cabin_c = 34.0, .target_c = 22.0, .outside_c = 31.0,
    .fan = 3, .ac = 1, .mode = 0,
    .volume = 12, .speed_comp = 1, .source = 1,
    .drive_mode = 1, /* Comfort */
    .lights = 0x07, .ambient = 6, .convenience = 0x01, .dimmer = 8,
    .crash_ctr = -1,
};

enum { DRIVE_NONE, DRIVE_ACCEPTED, DRIVE_NOT_READY, DRIVE_BATTERY_LOW, DRIVE_BRAKING };
static const char *const MODE_NAME[] = {"Eco", "Comfort", "Sport"};

/* Track lengths of the head unit's demo library, in seconds.  The ECU needs
 * them to move on to the next track at the end. */
static const int TRACK_S[] = {222, 245, 198, 271, 178, 312};
#define N_TRACKS (int)(sizeof(TRACK_S) / sizeof(TRACK_S[0]))

enum { MEDIA_PLAY = 1, MEDIA_PAUSE, MEDIA_TOGGLE, MEDIA_NEXT, MEDIA_PREV, MEDIA_SELECT };

static int fd, fd_chassis;
static int ids_coid = -1; /* used by the rx-comfort thread only */

/* BCM_Status 0x350, from the current state (caller holds st.lock). */
static void bcm_frame(struct zgw_can_frame *f)
{
    memset(f, 0, sizeof(*f));
    f->id = 0x350;
    f->dlc = 8;
    f->data[0] = (uint8_t)st.lights;
    f->data[1] = (uint8_t)st.ambient;
    f->data[2] = (uint8_t)st.convenience;
    f->data[3] = (uint8_t)st.doors_locked;
    f->data[4] = (uint8_t)st.dimmer;
    f->data[5] = (uint8_t)(st.crash_active | st.hazard << 1);
    f->data[6] = (uint8_t)(st.crash_us & 0xFF);
    f->data[7] = (uint8_t)(st.crash_us >> 8);
}

/*
 * One SRS_Crash frame from the gateway. Returns 1 = act now, -1 = refused
 * (reason in why), 0 = nothing to do. Caller holds st.lock.
 */
static int crash_input(const struct zgw_can_frame *f, uint64_t now, char *why, size_t n)
{
    const uint8_t *d = f->data;
    int crash = d[0] & 1;
    if (f->dlc < 8 || zgw_e2e_checksum(0x050, d) != d[ZGW_E2E_CHECKSUM_BYTE]) {
        st.crash_debounce = 0;
        snprintf(why, n, "crash frame with a bad checksum ignored");
        return crash ? -1 : 0;
    }
    int ctr = d[ZGW_E2E_COUNTER_BYTE] & 0x0F;
    int in_sequence = st.crash_ctr < 0 || ctr == ((st.crash_ctr + 1) & 0x0F);
    st.crash_ctr = ctr;
    if (!crash) {
        st.crash_debounce = 0;
        st.crash_first_ts = 0;
        return 0;
    }
    if (!in_sequence) {
        st.crash_debounce = 0;
        snprintf(why, n, "crash frame out of sequence (alive counter %d) ignored", ctr);
        return -1;
    }
    if (st.crash_active || ++st.crash_debounce < CRASH_DEBOUNCE) {
        return 0;
    }
    if (st.crash_first_ts == 0) { /* never seen on the chassis bus: not from the airbag unit */
        st.crash_debounce = 0;
        snprintf(why, n, "crash frame only on the comfort bus ignored");
        return -1;
    }
    /* A car in use - READY on (the driver is in it, e.g. hit from behind while
     * waiting at a light), or still moving - can crash. A parked car (READY off,
     * not moving) cannot: that is the thief's "crash". */
    if (!st.ready && now > st.moving_until_ns) {
        st.crash_debounce = 0;
        snprintf(why, n, "crash reported for a parked car - doors stay locked");
        return -1;
    }
    return 1;
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void handle(const struct zgw_can_frame *f, int from_comfort)
{
    const uint8_t *d = f->data;
    uint64_t now = zgw_now_ns();
    int crash = 0;
    char why[96] = "";
    struct zgw_can_frame bcm;
    /* Every input is taken from the one bus it belongs to. The VCU function is a
     * chassis node: its inputs (and the drive-mode request, which reaches the
     * chassis only through the gateway's checked request route) are never taken
     * from the comfort bus, where any comfort node could write them. The body and
     * comfort ECUs use the copies the gateway forwarded. */
    uint32_t id = zgw_can_id(f);
    int chassis_only = id == 0x230 || id == 0x100 || id == 0x340;
    int comfort_only = id == 0x310 || id == 0x330 || id == 0x360 || id == 0x370 ||
                       id == 0x260 || id == 0x210;
    if ((chassis_only && from_comfort) || (comfort_only && !from_comfort)) {
        return;
    }
    pthread_mutex_lock(&st.lock);
    switch (id) {
    case 0x050: /* SRS_Crash */
        if (!from_comfort) { /* chassis copy: timestamp only, never a decision */
            if ((d[0] & 1) && !st.crash_active) {
                if (st.crash_first_ts == 0) {
                    st.crash_first_ts = f->ts_ns;
                }
                st.crash_last_ts = f->ts_ns;
            }
            break;
        }
        crash = crash_input(f, now, why, sizeof(why));
        if (crash == 1) {
            st.crash_active = 1;
            st.hazard = 1;
            st.doors_locked = 0;
            st.mute = 1;
            st.playing = 0;
            uint64_t done = zgw_now_ns();
            uint64_t t0 = st.crash_first_ts ? st.crash_first_ts : f->ts_ns;
            uint64_t t1 = st.crash_last_ts ? st.crash_last_ts : f->ts_ns;
            uint64_t us = (done - t0) / 1000;
            st.crash_us = us > 65535 ? 65535 : (unsigned)us;
            st.crash_proc_us = (unsigned)((done - t1) / 1000);
            bcm_frame(&bcm); /* sent right away, not at the next tick */
        }
        break;
    case 0x260: /* ZCU_DoorStatus (forwarded) */
        if (from_comfort) {
            st.doors_open = d[0] & 0x1F;
        }
        break;
    case 0x310: /* HU_HvacRequest */
        st.target_c = clampi(d[0], 32, 60) * 0.5;
        st.fan = d[1] & 0x0F;
        st.fan = clampi(st.fan, 0, 7);
        st.ac = (d[1] >> 4) & 1;
        st.recirc = (d[1] >> 5) & 1;
        st.mode = (d[1] >> 6) & 3;
        printf("hvac: set %.1f C fan %d ac %d recirc %d mode %d\n", st.target_c, st.fan, st.ac,
               st.recirc, st.mode);
        break;
    case 0x330: /* HU_AudioRequest */
        st.volume = clampi(d[0] & 0x3F, 0, 40);
        st.mute = (d[0] >> 6) & 1;
        st.speed_comp = (d[0] >> 7) & 1;
        st.source = d[1] & 7;
        st.bass = clampi((int8_t)d[2], -10, 10);
        st.treble = clampi((int8_t)d[3], -10, 10);
        printf("audio: vol %d mute %d src %d bass %d treble %d comp %d\n", st.volume, st.mute,
               st.source, st.bass, st.treble, st.speed_comp);
        break;
    case 0x370: /* HU_MediaRequest */
        switch (d[0]) {
        case MEDIA_PLAY: st.playing = 1; break;
        case MEDIA_PAUSE: st.playing = 0; break;
        case MEDIA_TOGGLE: st.playing = !st.playing; break;
        case MEDIA_NEXT:
            st.track = (st.track + 1) % N_TRACKS;
            st.position_ds = 0;
            break;
        case MEDIA_PREV: /* like every player: restart first, then go back */
            if (st.position_ds <= 30) {
                st.track = (st.track + N_TRACKS - 1) % N_TRACKS;
            }
            st.position_ds = 0;
            break;
        case MEDIA_SELECT:
            if (d[1] < N_TRACKS) {
                st.track = d[1];
                st.position_ds = 0;
                st.playing = 1;
            }
            break;
        default:
            break;
        }
        printf("media: cmd %d -> track %d %s\n", d[0], st.track, st.playing ? "playing" : "paused");
        break;
    case 0x360: /* HU_BodyRequest */
        st.lights = d[0] & 0x07;
        st.ambient = clampi(d[1], 0, 10);
        st.convenience = d[2] & 0x07;
        st.dimmer = clampi(d[3], 1, 10);
        printf("bcm: lights %#x ambient %d convenience %#x dimmer %d\n", (unsigned)st.lights,
               st.ambient, (unsigned)st.convenience, st.dimmer);
        break;
    case 0x200: /* ECM_Vehicle */
        if (from_comfort) { /* forwarded copy: speed-compensated volume */
            st.speed_kmh = (d[0] | d[1] << 8) * 0.01;
            st.speed_ts = now;
        } else if (f->dlc >= 8 && zgw_e2e_checksum(0x200, d) == d[ZGW_E2E_CHECKSUM_BYTE] &&
                   (d[0] | d[1] << 8) * 0.01 > MOVING_KMH) {
            /* crash plausibility: "moving" only from a valid frame on the chassis bus */
            st.moving_until_ns = now + MOVING_HOLD_NS;
        }
        break;
    case 0x210: /* ECM_Engine (forwarded) */
        st.outside_c = d[2] * 0.5 - 40;
        break;
    /* ---- chassis bus: VCU drive-mode function ---- */
    case 0x230: /* VCU_Powertrain */
        st.gear = d[0] & 7;
        st.ready = d[0] >> 3 & 1;
        st.soc = d[1] * 0.5;
        if (st.ready && !st.prev_ready) { /* key cycle: driver inside, READY on */
            if (st.crash_active) {
                printf("bcm: key cycle - crash state cleared\n");
            }
            st.crash_active = st.hazard = st.mute = 0;
            st.crash_us = 0;
            st.crash_first_ts = st.crash_last_ts = 0;
            if (st.doors_locked) {
                printf("bcm: READY - doors unlocked\n");
            }
            st.doors_locked = 0;
        }
        st.prev_ready = st.ready;
        break;
    case 0x100: /* ESC_Brake */
        st.abs_active = d[2] >> 1 & 1;
        break;
    case 0x340: { /* HU_DriveModeRequest, via the gateway request route */
        int want = d[0] & 3;
        if (want > 2) {
            break;
        }
        if (!st.ready) {
            st.drive_result = DRIVE_NOT_READY;
        } else if (st.abs_active) {
            st.drive_result = DRIVE_BRAKING;
        } else if (want == 2 && st.soc < 15.0) {
            st.drive_result = DRIVE_BATTERY_LOW;
        } else {
            st.drive_mode = want;
            st.drive_result = DRIVE_ACCEPTED;
        }
        st.drive_count = (st.drive_count + 1) & 0xFF;
        printf("vcu: drive mode request %s -> %s (result %d)\n", MODE_NAME[want],
               MODE_NAME[st.drive_mode], st.drive_result);
        break;
    }
    default:
        break;
    }
    unsigned crash_us = st.crash_us, proc_us = st.crash_proc_us;
    int reason = crash == -1 ? (strstr(why, "checksum") ? 0 : strstr(why, "parked") ? 2 : 1) : -1;
    unsigned refused = 0;
    if (reason >= 0) {
        refused = ++st.refused[reason];
    }
    pthread_mutex_unlock(&st.lock);

    if (crash == 1) {
        if (write(fd, &bcm, sizeof(bcm)) != (ssize_t)sizeof(bcm)) {
            perror("comfort: write crash response");
        }
        printf("bcm: CRASH - doors unlocked, hazard lights on, audio muted: %u us after the "
               "first crash frame (2-frame confirmation), %u us after the confirming frame\n",
               crash_us, proc_us);
    } else if (crash == -1) {
        static uint64_t next_log[3];
        if (now >= next_log[reason]) { /* per reason: one line and one IDS report per 2 s */
            next_log[reason] = now + 2 * ZGW_NS_PER_SEC;
            printf("bcm: %s (%u so far)\n", why, refused);
            if (reason == 2) {
                struct zgw_msg_ids_report r;
                memset(&r, 0, sizeof(r));
                r.hdr.type = ZGW_MSG_IDS_REPORT;
                r.type = ZGW_ALERT_PLAUSIBILITY;
                r.id = 0x050;
                r.bus = ZGW_BUS_COMFORT;
                snprintf(r.text, sizeof(r.text), "BCM: crash while parked, refused");
                if (zgw_request(&ids_coid, ZGW_IDS_NAME, &r, sizeof(r), NULL, 0) != 0) {
                    fprintf(stderr, "bcm: IDS report failed: %s\n", strerror(errno));
                }
            }
        }
    }
    fflush(stdout);
}

static void *rx_thread(void *arg)
{
    int bus_fd = (int)(intptr_t)arg;
    zgw_name_thread(bus_fd == fd ? "rx-comfort" : "rx-chassis");
    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(bus_fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("comfort: read");
            exit(EXIT_FAILURE);
        }
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            handle(&frames[i], bus_fd == fd);
        }
    }
    return NULL;
}

/* One 100 ms step of the HVAC model + status transmission. */
static void tick(void)
{
    struct zgw_can_frame f[3];
    memset(f, 0, sizeof(f));
    double dt = TICK_MS / 1000.0;

    pthread_mutex_lock(&st.lock);
    double airflow = st.fan / 7.0;
    double supply = st.ac ? 8.0 : st.outside_c;      /* evaporator outlet */
    if (st.target_c > st.cabin_c + 0.5) {
        supply = 45.0;                                /* heater core      */
    }
    double heat_in = (st.outside_c - st.cabin_c) * (st.recirc ? 0.002 : 0.006); /* leakage + sun */
    double hvac = (supply - st.cabin_c) * 0.03 * airflow;
    if ((supply < st.cabin_c && st.cabin_c <= st.target_c) ||
        (supply > st.cabin_c && st.cabin_c >= st.target_c)) {
        hvac *= 0.1;                                  /* at set point: modulate down */
    }
    st.cabin_c += (heat_in + hvac) * dt; /* ~0.3 C/s at full fan: fast enough to watch */
    st.compressor_w = (st.ac && st.fan) ? 400 + 2500 * airflow * (st.cabin_c > st.target_c) : 0;

    int speed_valid = zgw_now_ns() - st.speed_ts < SPEED_TIMEOUT_MS * ZGW_NS_PER_MS;
    int effective = st.mute ? 0 : st.volume;
    if (st.speed_comp && speed_valid && !st.mute) {
        effective += (int)(st.speed_kmh / 20.0); /* +1 step per 20 km/h */
    }

    f[0].id = 0x300; /* HVAC_Status */
    f[0].dlc = 8;
    f[0].data[0] = (uint8_t)clampi((int)((st.cabin_c + 10) / 0.5 + 0.5), 0, 255);
    f[0].data[1] = (uint8_t)(st.target_c / 0.5 + 0.5);
    f[0].data[2] = (uint8_t)(st.fan | st.ac << 4 | st.recirc << 5 | st.mode << 6);
    f[0].data[3] = (uint8_t)clampi((int)(st.compressor_w / 25), 0, 200);

    f[1].id = 0x320; /* AUDIO_Status */
    f[1].dlc = 8;
    f[1].data[0] = (uint8_t)(st.volume | st.mute << 6 | st.speed_comp << 7);
    f[1].data[1] = (uint8_t)st.source;
    f[1].data[2] = (uint8_t)clampi(effective, 0, 63);
    f[1].data[3] = (uint8_t)(int8_t)st.bass;
    f[1].data[4] = (uint8_t)(int8_t)st.treble;
    if (st.playing) {
        st.position_ds += TICK_MS / 100;
        if (st.position_ds >= TRACK_S[st.track] * 10) {
            st.track = (st.track + 1) % N_TRACKS;
            st.position_ds = 0;
        }
    }
    f[1].data[5] = (uint8_t)(st.track | st.playing << 7);
    f[1].data[6] = (uint8_t)(st.position_ds & 0xFF);
    f[1].data[7] = (uint8_t)(st.position_ds >> 8);

    /* BCM: auto-lock above 15 km/h, unlock when the driver shifts into P */
    uint64_t now = zgw_now_ns();
    if ((st.convenience & 1) && !st.crash_active) {
        if (speed_valid && st.speed_kmh > 15.0) {
            st.doors_locked = 1;
        } else if (st.gear == 0 && st.prev_gear != 0) {
            st.doors_locked = 0;
        }
    }
    st.prev_gear = st.gear;
    /* walk-away lock: READY off, P, every door closed for 3 s */
    if (!st.ready && st.gear == 0 && st.doors_open == 0 && !st.crash_active) {
        if (st.walkaway_since == 0) {
            st.walkaway_since = now;
        } else if (!st.doors_locked && now - st.walkaway_since > WALKAWAY_NS) {
            st.doors_locked = 1;
            printf("bcm: walk-away lock - doors locked\n");
            fflush(stdout);
        }
    } else {
        st.walkaway_since = 0;
    }
    bcm_frame(&f[2]);

    struct zgw_can_frame vcu;
    memset(&vcu, 0, sizeof(vcu));
    vcu.id = 0x234; /* VCU_DriveMode */
    vcu.dlc = 8;
    vcu.data[0] = (uint8_t)(st.drive_mode | st.drive_result << 4);
    vcu.data[1] = (uint8_t)st.drive_count;
    pthread_mutex_unlock(&st.lock);

    if (write(fd, f, sizeof(f)) != (ssize_t)sizeof(f)) {
        perror("comfort: write");
    }
    if (write(fd_chassis, &vcu, sizeof(vcu)) != (ssize_t)sizeof(vcu)) {
        perror("comfort: write vcan0");
    }
}

int main(int argc, char **argv)
{
    int prio = 15;
    int opt;
    while ((opt = getopt(argc, argv, "p:h")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p prio]\n", argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    zgw_set_fifo_priority(prio);

    fd = zgw_vcan_open(ZGW_BUS_COMFORT, O_RDWR);
    if (fd == -1) {
        fprintf(stderr, "comfort: /dev/vcan1: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    fd_chassis = zgw_vcan_open(ZGW_BUS_CHASSIS, O_RDWR); /* the simulated VCU node */
    if (fd_chassis == -1) {
        fprintf(stderr, "comfort: /dev/vcan0: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    int chid = ChannelCreate(0);
    if (chid == -1 || zgw_start_tick_timer(chid, TICK_MS, prio) != 0) {
        perror("comfort: timer");
        return EXIT_FAILURE;
    }
    pthread_t tid;
    pthread_create(&tid, NULL, rx_thread, (void *)(intptr_t)fd);
    pthread_create(&tid, NULL, rx_thread, (void *)(intptr_t)fd_chassis);

    printf("zgw-comfort %s: HVAC + audio/media + BCM on vcan1, VCU drive mode on vcan0 (prio %d)\n",
           ZGW_VERSION, prio);
    fflush(stdout);

    struct zgw_heartbeat hb;
    zgw_heartbeat_init(&hb);
    struct _pulse pulse;
    /* Set-up done (bus open, names and sockets bound): leave root for good. */
    zgw_drop_root("zgw-comfort", ZGW_UID_COMFORT);

    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("comfort: MsgReceivePulse");
            return EXIT_FAILURE;
        }
        if (pulse.code == ZGW_PULSE_TICK) {
            tick();
            zgw_heartbeat_beat(&hb);
        }
    }
}
