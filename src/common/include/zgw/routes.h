/*
 * routes.h - routing / supervision table (config/routes.conf).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_ROUTES_H
#define ZGW_ROUTES_H

#include <stdint.h>

#include "zgw/can.h"

#define ZGW_MAX_ROUTES     64
#define ZGW_ROUTES_DEFAULT "/data/zgw/etc/routes.conf"
#define ZGW_ROUTE_LOCAL    (-1) /* dst "-": the message stays on its bus */

enum zgw_domain {
    ZGW_DOMAIN_SAFETY = 0,
    ZGW_DOMAIN_COMFORT = 1,
    ZGW_DOMAIN_COUNT
};

struct zgw_route {
    uint32_t id;        /* with ZGW_CAN_EFF_FLAG for 29-bit ids */
    uint8_t src;        /* bus it must originate on             */
    int8_t dst;         /* bus to forward to, or ZGW_ROUTE_LOCAL */
    uint8_t domain;     /* enum zgw_domain                      */
    uint8_t e2e;        /* counter + checksum protected         */
    uint32_t period_ms; /* 0 = event driven                     */
    char name[24];
};

struct zgw_routes {
    struct zgw_route route[ZGW_MAX_ROUTES];
    unsigned count;
    int16_t sff_index[ZGW_CAN_SFF_MASK + 1]; /* 11-bit id -> route index, -1 = none */
};

/* Load the table; prints a message and returns -1 on error. */
int zgw_routes_load(const char *path, struct zgw_routes *rt);

/* O(1) for 11-bit ids.  Returns NULL if the id is not in the table. */
const struct zgw_route *zgw_routes_find(const struct zgw_routes *rt, uint32_t id);

static inline const char *zgw_domain_name(unsigned d)
{
    return d == ZGW_DOMAIN_SAFETY ? "safety" : "comfort";
}

#endif /* ZGW_ROUTES_H */
