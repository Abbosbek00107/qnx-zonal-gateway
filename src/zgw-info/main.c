/*
 * zgw-info - inspect a QNX target and measure baseline timer jitter.
 *
 * This is the first tool of the project. It answers two questions before we
 * build anything real-time on a target:
 *   1. What is this system?  (QNX release, CPUs, clock tick, priority range)
 *   2. How precisely does a periodic thread wake up here?  (jitter test)
 *
 * QNX-specific APIs used:
 *   - _syspage_ptr / SYSPAGE_ENTRY()  system page: CPU count, cycle counter rate
 *   - ClockPeriod()                   read the kernel tick resolution
 *                                     (QNX 8.0 no longer lets apps change it)
 *   - ClockCycles()                   free-running CPU cycle counter
 *   - TIMER_PRECISE                   QNX timer flag: expire on the exact
 *                                     deadline instead of the next tick
 *
 * Usage:
 *   zgw-info                       print system info only
 *   zgw-info -n 2000 -i 1000       2000 wake-ups, 1000 us period
 *   zgw-info -p 50                 run the test thread at SCHED_FIFO prio 50
 *   zgw-info -P                    use high-resolution (TIMER_PRECISE) wake-ups
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "zgw/zgw.h"

struct options {
    unsigned iterations; /* 0 = info only */
    unsigned period_us;
    int priority;        /* 0 = keep inherited priority */
    int precise;         /* 1 = add TIMER_PRECISE to the sleep flags */
};

static void usage(const char *prog)
{
    fprintf(stderr, "usage: %s [-n iterations] [-i period_us] [-p fifo_prio] [-P]\n",
            prog);
}

static int parse_args(int argc, char **argv, struct options *opt)
{
    int c;
    while ((c = getopt(argc, argv, "n:i:p:Ph")) != -1) {
        switch (c) {
        case 'n': opt->iterations = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'i': opt->period_us = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'p': opt->priority = atoi(optarg); break;
        case 'P': opt->precise = 1; break;
        default: usage(argv[0]); return -1;
        }
    }
    if (opt->period_us == 0) {
        fprintf(stderr, "period must be > 0\n");
        return -1;
    }
    return 0;
}

static void print_system_info(void)
{
    struct utsname u;
    struct _clockperiod cp;
    uint64_t cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;

    uname(&u);
    printf("QNX Zonal Gateway - zgw-info %s\n", ZGW_VERSION);
    printf("  system        : %s %s (%s, %s)\n", u.sysname, u.release, u.machine,
           u.version);
    printf("  CPUs          : %u\n", (unsigned)_syspage_ptr->num_cpu);
    printf("  cycle counter : %" PRIu64 " Hz\n", cycles_per_sec);

    if (ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0) == 0) {
        printf("  kernel tick   : %lu ns\n", (unsigned long)cp.nsec);
    }
    printf("  FIFO prio     : %d .. %d\n", sched_get_priority_min(SCHED_FIFO),
           sched_get_priority_max(SCHED_FIFO));
}

static int set_priority(int prio)
{
    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "pthread_setschedparam(FIFO, %d) failed: %s\n", prio,
                strerror(rc));
        return -1;
    }
    return 0;
}

/* Wake up every period_us using an ABSOLUTE deadline (no drift accumulation)
 * and record how late each wake-up was. */
static int run_jitter_test(const struct options *opt)
{
    const uint64_t period_ns = (uint64_t)opt->period_us * ZGW_NS_PER_US;
    uint64_t lat_min = UINT64_MAX, lat_max = 0, lat_sum = 0;
    const int flags = TIMER_ABSTIME | (opt->precise ? (int)TIMER_PRECISE : 0);
    uint64_t next = zgw_now_ns() + period_ns;
    uint64_t c0 = ClockCycles();

    for (unsigned i = 0; i < opt->iterations; i++) {
        struct timespec deadline = zgw_ns_to_timespec(next);
        int rc = clock_nanosleep(CLOCK_MONOTONIC, flags, &deadline, NULL);
        if (rc != 0) {
            fprintf(stderr, "clock_nanosleep: %s\n", strerror(rc));
            return -1;
        }
        uint64_t late = zgw_now_ns() - next;
        if (late < lat_min) lat_min = late;
        if (late > lat_max) lat_max = late;
        lat_sum += late;
        next += period_ns;
    }

    uint64_t cycles = ClockCycles() - c0;
    double elapsed_s = (double)cycles / (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;

    printf("\nJitter test: %u wake-ups, period %u us, %s timer, %.3f s elapsed\n",
           opt->iterations, opt->period_us, opt->precise ? "precise" : "tick-based",
           elapsed_s);
    printf("  wake-up latency  min %7.1f us   avg %7.1f us   max %7.1f us\n",
           (double)lat_min / 1e3, (double)lat_sum / opt->iterations / 1e3,
           (double)lat_max / 1e3);
    return 0;
}

int main(int argc, char **argv)
{
    struct options opt = { .iterations = 0, .period_us = 1000, .priority = 0,
                           .precise = 0 };

    if (parse_args(argc, argv, &opt) != 0) {
        return EXIT_FAILURE;
    }

    print_system_info();

    if (opt.iterations == 0) {
        return EXIT_SUCCESS;
    }
    if (opt.priority && set_priority(opt.priority) != 0) {
        return EXIT_FAILURE;
    }
    return run_jitter_test(&opt) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
