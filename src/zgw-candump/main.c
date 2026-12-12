/*
 * zgw-candump - print frames seen on one or more virtual CAN buses.
 *
 *   zgw-candump            # bus 0
 *   zgw-candump 0 1        # both buses, one reader thread each
 *   zgw-candump -s 0       # statistics via devctl() instead of frames
 *
 * Each reader thread blocks in read() inside devc-vcan until frames arrive -
 * it uses no CPU while the bus is quiet.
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
#include <devctl.h>

#include "zgw/can.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

static pthread_mutex_t print_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t start_ns;
static long max_frames = -1; /* -n: stop after this many frames (all buses) */
static long printed;

static void *dump_bus(void *arg)
{
    unsigned bus = (unsigned)(uintptr_t)arg;
    int fd = zgw_vcan_open(bus, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "vcan%u: %s%s\n", bus, strerror(errno),
                errno == ENOENT ? " (is devc-vcan running?)" : "");
        exit(EXIT_FAILURE);
    }

    struct zgw_can_frame frames[32];
    for (;;) {
        ssize_t n = read(fd, frames, sizeof(frames));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("read");
            exit(EXIT_FAILURE);
        }
        uint64_t now = zgw_now_ns();
        pthread_mutex_lock(&print_lock);
        for (size_t i = 0; i < (size_t)n / sizeof(frames[0]); i++) {
            char text[80];
            zgw_format_frame(&frames[i], text, sizeof(text));
            printf("(%10.6f) vcan%u %s%s   lat %4llu us\n",
                   (double)(frames[i].ts_ns - start_ns) / 1e9, bus, text,
                   (frames[i].flags & ZGW_CANF_FROM_NET) ? "  net" : "",
                   (unsigned long long)((now - frames[i].ts_ns) / ZGW_NS_PER_US));
            if (max_frames > 0 && ++printed >= max_frames) {
                fflush(stdout);
                exit(EXIT_SUCCESS);
            }
        }
        fflush(stdout);
        pthread_mutex_unlock(&print_lock);
    }
    return NULL;
}

static int print_stats(unsigned bus)
{
    int fd = zgw_vcan_open(bus, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "vcan%u: %s\n", bus, strerror(errno));
        return -1;
    }
    struct zgw_vcan_stats st;
    int err = devctl(fd, ZGW_DCMD_VCAN_GET_STATS, &st, sizeof(st), NULL);
    close(fd);
    if (err != EOK) {
        fprintf(stderr, "vcan%u: devctl: %s\n", bus, strerror(err));
        return -1;
    }
    /* `readers` includes the fd we opened for this query. */
    printf("vcan%u: frames %llu (net %llu)  overruns %llu  readers %u  blocked %u  ring %u\n",
           bus, (unsigned long long)st.frames_total, (unsigned long long)st.frames_from_net,
           (unsigned long long)st.overruns, st.readers - 1, st.blocked_readers,
           st.ring_size);
    return 0;
}

int main(int argc, char **argv)
{
    int stats = 0;
    int opt;
    while ((opt = getopt(argc, argv, "sn:h")) != -1) {
        switch (opt) {
        case 's': stats = 1; break;
        case 'n': max_frames = atol(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-s] [-n count] [bus ...]\n", argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }

    unsigned list[ZGW_VCAN_MAX_BUSES];
    unsigned count = 0;
    for (int i = optind; i < argc && count < ZGW_VCAN_MAX_BUSES; i++) {
        list[count++] = (unsigned)atoi(argv[i]);
    }
    if (count == 0) {
        list[count++] = 0;
    }

    if (stats) {
        int rc = EXIT_SUCCESS;
        for (unsigned i = 0; i < count; i++) {
            if (print_stats(list[i]) != 0) {
                rc = EXIT_FAILURE;
            }
        }
        return rc;
    }

    start_ns = zgw_now_ns();
    pthread_t tids[ZGW_VCAN_MAX_BUSES];
    for (unsigned i = 0; i < count; i++) {
        pthread_create(&tids[i], NULL, dump_bus, (void *)(uintptr_t)list[i]);
    }
    for (unsigned i = 0; i < count; i++) {
        pthread_join(tids[i], NULL);
    }
    return EXIT_SUCCESS;
}
