/*
 * routes.c - parser for config/routes.conf.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zgw/routes.h"

int zgw_routes_load(const char *path, struct zgw_routes *rt)
{
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        perror(path);
        return -1;
    }
    memset(rt, 0, sizeof(*rt));
    memset(rt->sff_index, 0xFF, sizeof(rt->sff_index)); /* all -1 */

    char line[256];
    unsigned lineno = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash != NULL) {
            *hash = '\0';
        }
        char id_s[16], dst_s[8], dom_s[16], name[24] = "";
        unsigned src, period, e2e;
        int n = sscanf(line, "%15s %u %7s %15s %u %u %23s", id_s, &src, dst_s, dom_s,
                       &period, &e2e, name);
        if (n <= 0) {
            continue; /* blank or comment */
        }
        if (n < 6 || rt->count >= ZGW_MAX_ROUTES || src >= ZGW_VCAN_MAX_BUSES) {
            fprintf(stderr, "%s:%u: invalid route\n", path, lineno);
            fclose(fp);
            return -1;
        }
        struct zgw_route *r = &rt->route[rt->count];
        unsigned long id = strtoul(id_s, NULL, 16);
        r->id = id > ZGW_CAN_SFF_MASK ? ((uint32_t)id | ZGW_CAN_EFF_FLAG) : (uint32_t)id;
        r->src = (uint8_t)src;
        r->dst = (int8_t)(strcmp(dst_s, "-") == 0 ? ZGW_ROUTE_LOCAL : atoi(dst_s));
        r->domain = strcmp(dom_s, "safety") == 0 ? ZGW_DOMAIN_SAFETY : ZGW_DOMAIN_COMFORT;
        r->period_ms = period;
        r->e2e = e2e != 0;
        snprintf(r->name, sizeof(r->name), "%s", name);
        if (!(r->id & ZGW_CAN_EFF_FLAG)) {
            rt->sff_index[r->id] = (int16_t)rt->count;
        }
        rt->count++;
    }
    fclose(fp);
    return 0;
}

const struct zgw_route *zgw_routes_find(const struct zgw_routes *rt, uint32_t id)
{
    if (!(id & ZGW_CAN_EFF_FLAG)) {
        int idx = rt->sff_index[id & ZGW_CAN_SFF_MASK];
        return idx < 0 ? NULL : &rt->route[idx];
    }
    for (unsigned i = 0; i < rt->count; i++) {
        if (rt->route[i].id == id) {
            return &rt->route[i];
        }
    }
    return NULL;
}
