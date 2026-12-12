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
 *   sends     HVAC_Status     0x300   every 100 ms
 *             AUDIO_Status    0x320   every 100 ms
 *             BCM_Status      0x350   every 100 ms
 *
 * The BCM keeps the convenience settings (automatic headlights, daytime
 * running lights, welcome light, ambient light level, auto-lock, mirror
 * folding, child lock, display dimmer) and acts on them: with auto-lock the doors lock above
 * 15 km/h and unlock in P.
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
} st = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cabin_c = 34.0, .target_c = 22.0, .outside_c = 31.0,
    .fan = 3, .ac = 1, .mode = 0,
    .volume = 12, .speed_comp = 1, .source = 1,
    .drive_mode = 1, /* Comfort */
    .lights = 0x07, .ambient = 6, .convenience = 0x01, .dimmer = 8,
};

enum { DRIVE_NONE, DRIVE_ACCEPTED, DRIVE_NOT_READY, DRIVE_BATTERY_LOW, DRIVE_BRAKING };
static const char *const MODE_NAME[] = {"Eco", "Comfort", "Sport"};

/* Track lengths of the head unit's demo library, in seconds.  The ECU needs
 * them to move on to the next track at the end. */
static const int TRACK_S[] = {222, 245, 198, 271, 178, 312};
#define N_TRACKS (int)(sizeof(TRACK_S) / sizeof(TRACK_S[0]))

enum { MEDIA_PLAY = 1, MEDIA_PAUSE, MEDIA_TOGGLE, MEDIA_NEXT, MEDIA_PREV, MEDIA_SELECT };

static int fd, fd_chassis;

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void handle(const struct zgw_can_frame *f)
{
    const uint8_t *d = f->data;
    pthread_mutex_lock(&st.lock);
    switch (zgw_can_id(f)) {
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
    case 0x200: /* ECM_Vehicle (forwarded) */
        st.speed_kmh = (d[0] | d[1] << 8) * 0.01;
        st.speed_ts = zgw_now_ns();
        break;
    case 0x210: /* ECM_Engine (forwarded) */
        st.outside_c = d[2] * 0.5 - 40;
        break;
    /* ---- chassis bus: VCU drive-mode function ---- */
    case 0x230: /* VCU_Powertrain */
        st.gear = d[0] & 7;
        st.ready = d[0] >> 3 & 1;
        st.soc = d[1] * 0.5;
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
    pthread_mutex_unlock(&st.lock);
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
            handle(&frames[i]);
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

    /* BCM: auto-lock above 15 km/h, unlock in P */
    if (st.convenience & 1) {
        if (speed_valid && st.speed_kmh > 15.0) {
            st.doors_locked = 1;
        } else if (st.gear == 0) {
            st.doors_locked = 0;
        }
    }
    f[2].id = 0x350; /* BCM_Status */
    f[2].dlc = 8;
    f[2].data[0] = (uint8_t)st.lights;
    f[2].data[1] = (uint8_t)st.ambient;
    f[2].data[2] = (uint8_t)st.convenience;
    f[2].data[3] = (uint8_t)st.doors_locked;
    f[2].data[4] = (uint8_t)st.dimmer;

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
