/*
 * zgw-load - CPU load generator for the mixed-criticality demonstration.
 *
 *   zgw-load -p 20 -d 20        busy-loop on every CPU at SCHED_FIFO 20 for 20 s
 *   zgw-load -p 20 -c 1         one CPU only
 *
 * Models a misbehaving infotainment / application workload.  Each thread is
 * pinned to one CPU with a QNX run mask (ThreadCtl(_NTO_TCTL_RUNMASK)), so
 * together they saturate the whole machine.  A SCHED_FIFO thread that never
 * blocks starves every thread below its priority on that CPU - exactly the
 * situation priorities must handle.  Above it nothing changes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#include "zgw/util.h"
#include "zgw/zgw.h"

static int prio = 20;
static uint64_t end_ns;

static void *burn(void *arg)
{
    unsigned cpu = (unsigned)(uintptr_t)arg;
    char name[16];
    snprintf(name, sizeof(name), "burn-cpu%u", cpu);
    zgw_name_thread(name);

    /* Pin this thread to one CPU. */
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu)) == -1) {
        perror("ThreadCtl(RUNMASK)");
    }
    int err = zgw_set_fifo_priority(prio);
    if (err != EOK) {
        fprintf(stderr, "priority %d: %s\n", prio, strerror(err));
    }
    volatile uint64_t x = 0;
    while (end_ns == 0 || zgw_now_ns() < end_ns) {
        for (int i = 0; i < 100000; i++) {
            x += (uint64_t)i;
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    unsigned ncpu = _syspage_ptr->num_cpu;
    double duration = 0;
    int opt;
    while ((opt = getopt(argc, argv, "p:d:c:h")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'd': duration = atof(optarg); break;
        case 'c': ncpu = (unsigned)atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p fifo_prio] [-d seconds, 0=forever] [-c cpus]\n",
                    argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (ncpu == 0 || ncpu > _syspage_ptr->num_cpu) {
        ncpu = _syspage_ptr->num_cpu;
    }
    if (duration > 0) {
        end_ns = zgw_now_ns() + (uint64_t)(duration * 1e9);
    }
    printf("zgw-load: %u busy thread(s) at FIFO %d for %s\n", ncpu, prio,
           duration > 0 ? "a limited time" : "ever (slay zgw-load to stop)");
    fflush(stdout);

    pthread_t tids[64];
    for (unsigned c = 0; c < ncpu && c < 64; c++) {
        pthread_create(&tids[c], NULL, burn, (void *)(uintptr_t)c);
    }
    for (unsigned c = 0; c < ncpu && c < 64; c++) {
        pthread_join(tids[c], NULL);
    }
    return EXIT_SUCCESS;
}
