/*
 * zgw-cansend - transmit frames on a virtual CAN bus.
 *
 *   zgw-cansend 0 123#DEADBEEF                 # one frame on vcan0
 *   zgw-cansend -r 100 -c 500 1 3E9#0102       # 500 frames at 100 Hz on vcan1
 *
 * Periodic sending uses absolute deadlines (clock_nanosleep TIMER_ABSTIME),
 * so the period does not drift with the time spent in write().
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "zgw/can.h"
#include "zgw/util.h"
#include "zgw/zgw.h"

int main(int argc, char **argv)
{
    double rate_hz = 0;
    long count = 1;
    int prio = 0;
    int opt;

    while ((opt = getopt(argc, argv, "r:c:p:h")) != -1) {
        switch (opt) {
        case 'r': rate_hz = atof(optarg); break;
        case 'c': count = atol(optarg); break;
        case 'p': prio = atoi(optarg); break;
        default: goto usage;
        }
    }
    if (argc - optind != 2) {
        goto usage;
    }

    unsigned bus = (unsigned)atoi(argv[optind]);
    struct zgw_can_frame frame;
    if (zgw_parse_frame(argv[optind + 1], &frame) != 0) {
        fprintf(stderr, "bad frame '%s' (expected ID#HEXDATA)\n", argv[optind + 1]);
        return EXIT_FAILURE;
    }
    if (rate_hz > 0 && count == 1) {
        count = 0; /* -r without -c: send forever */
    }
    int err = zgw_set_fifo_priority(prio);
    if (err != EOK) {
        fprintf(stderr, "priority %d: %s\n", prio, strerror(err));
    }

    int fd = zgw_vcan_open(bus, O_WRONLY);
    if (fd == -1) {
        fprintf(stderr, "vcan%u: %s%s\n", bus, strerror(errno),
                errno == ENOENT ? " (is devc-vcan running?)" : "");
        return EXIT_FAILURE;
    }

    uint64_t period = rate_hz > 0 ? (uint64_t)(1e9 / rate_hz) : 0;
    uint64_t next = zgw_now_ns();
    for (long i = 0; count == 0 || i < count; i++) {
        if (write(fd, &frame, sizeof(frame)) != (ssize_t)sizeof(frame)) {
            perror("write");
            return EXIT_FAILURE;
        }
        if (period != 0) {
            next += period;
            struct timespec ts = zgw_ns_to_timespec(next);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        }
    }
    close(fd);
    return EXIT_SUCCESS;

usage:
    fprintf(stderr,
            "usage: %s [-r rate_hz] [-c count] [-p fifo_prio] <bus> <ID#DATA>\n"
            "  -r  send periodically at this rate (forever unless -c is given)\n"
            "  -c  number of frames (default 1)\n",
            argv[0]);
    return EXIT_FAILURE;
}
