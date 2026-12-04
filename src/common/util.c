/*
 * util.c - helpers shared by all components.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zgw/util.h"

int zgw_set_fifo_priority(int priority)
{
    if (priority <= 0) {
        return 0;
    }
    struct sched_param sp = {.sched_priority = priority};
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

int zgw_vcan_open(unsigned bus, int flags)
{
    char path[32];
    snprintf(path, sizeof(path), ZGW_VCAN_PATH_FMT, bus);
    return open(path, flags);
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = tolower(c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

int zgw_parse_frame(const char *text, struct zgw_can_frame *out)
{
    memset(out, 0, sizeof(*out));
    const char *hash = strchr(text, '#');
    if (hash == NULL || hash == text) {
        return -1;
    }
    size_t idlen = (size_t)(hash - text);
    char *end;
    unsigned long id = strtoul(text, &end, 16);
    if (end != hash) {
        return -1;
    }
    if (idlen > 3 || id > ZGW_CAN_SFF_MASK) { /* 8 hex digits = extended frame */
        if (id > ZGW_CAN_EFF_MASK) {
            return -1;
        }
        out->id = (uint32_t)id | ZGW_CAN_EFF_FLAG;
    } else {
        out->id = (uint32_t)id;
    }

    const char *p = hash + 1;
    while (*p != '\0') {
        if (*p == '.') { /* allow 11.22.33 separators */
            p++;
            continue;
        }
        int hi = hexval(p[0]);
        int lo = hi < 0 ? -1 : hexval(p[1]);
        if (lo < 0 || out->dlc >= ZGW_CAN_MAX_DLC) {
            return -1;
        }
        out->data[out->dlc++] = (uint8_t)(hi << 4 | lo);
        p += 2;
    }
    return 0;
}

void zgw_format_frame(const struct zgw_can_frame *f, char *buf, size_t len)
{
    int n;
    if (f->id & ZGW_CAN_EFF_FLAG) {
        n = snprintf(buf, len, "%08X  [%u] ", zgw_can_id(f), f->dlc);
    } else {
        n = snprintf(buf, len, "     %03X  [%u] ", zgw_can_id(f), f->dlc);
    }
    for (unsigned i = 0; i < f->dlc && n > 0 && (size_t)n < len; i++) {
        n += snprintf(buf + n, len - (size_t)n, " %02X", f->data[i]);
    }
}

void zgw_name_thread(const char *name)
{
    pthread_setname_np(pthread_self(), name);
}
