/*
 * zgw.h - common definitions shared by all QNX Zonal Gateway components.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_ZGW_H
#define ZGW_ZGW_H

#include <stdint.h>
#include <time.h>

#define ZGW_VERSION "0.1.0"

#define ZGW_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define ZGW_NS_PER_US  1000ULL
#define ZGW_NS_PER_MS  1000000ULL
#define ZGW_NS_PER_SEC 1000000000ULL

/* Monotonic time in nanoseconds - never jumps backwards, unaffected by
 * wall-clock changes. Use this for every latency / timing measurement. */
static inline uint64_t zgw_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * ZGW_NS_PER_SEC + (uint64_t)ts.tv_nsec;
}

static inline struct timespec zgw_ns_to_timespec(uint64_t ns)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / ZGW_NS_PER_SEC);
    ts.tv_nsec = (long)(ns % ZGW_NS_PER_SEC);
    return ts;
}

#endif /* ZGW_ZGW_H */
