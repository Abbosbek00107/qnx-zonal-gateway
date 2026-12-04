/*
 * stats.h - fixed-size latency statistics (no allocation, O(1) update).
 *
 * Histogram buckets are powers of two in microseconds:
 *   bucket 0: < 2 us, bucket 1: < 4 us, ... bucket 19: >= 524 ms
 * Percentiles are reported as the upper bound of the bucket that contains them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_STATS_H
#define ZGW_STATS_H

#include <stdint.h>

#define ZGW_LAT_BUCKETS 20

struct zgw_lat_stats {
    uint64_t count;
    uint64_t sum_ns;
    uint64_t min_ns;
    uint64_t max_ns;
    uint64_t deadline_ns;   /* frames slower than this are deadline misses */
    uint64_t deadline_miss;
    uint32_t hist[ZGW_LAT_BUCKETS];
};

static inline void zgw_lat_reset(struct zgw_lat_stats *s, uint64_t deadline_ns)
{
    *s = (struct zgw_lat_stats){.min_ns = UINT64_MAX, .deadline_ns = deadline_ns};
}

static inline void zgw_lat_add(struct zgw_lat_stats *s, uint64_t ns)
{
    s->count++;
    s->sum_ns += ns;
    if (ns < s->min_ns) {
        s->min_ns = ns;
    }
    if (ns > s->max_ns) {
        s->max_ns = ns;
    }
    if (s->deadline_ns != 0 && ns > s->deadline_ns) {
        s->deadline_miss++;
    }
    uint64_t us = ns / 1000;
    unsigned b = 0;
    while (b < ZGW_LAT_BUCKETS - 1 && us >= (2ULL << b)) {
        b++;
    }
    s->hist[b]++;
}

/* Upper bound (us) of the bucket containing percentile p (0..100). */
static inline uint64_t zgw_lat_percentile_us(const struct zgw_lat_stats *s, double p)
{
    if (s->count == 0) {
        return 0;
    }
    uint64_t target = (uint64_t)((double)s->count * p / 100.0);
    uint64_t seen = 0;
    for (unsigned b = 0; b < ZGW_LAT_BUCKETS; b++) {
        seen += s->hist[b];
        if (seen > target) {
            return 2ULL << b;
        }
    }
    return 2ULL << (ZGW_LAT_BUCKETS - 1);
}

#endif /* ZGW_STATS_H */
