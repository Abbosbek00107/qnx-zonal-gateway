/*
 * watchdog.h - status interface of zgw-watchdog (name "zgw-watchdog").
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_WATCHDOG_H
#define ZGW_WATCHDOG_H

#include <stdint.h>

#include "zgw/ipc.h"

#define ZGW_MSG_WD_GET_STATUS (_IO_MAX + 0x180)
#define ZGW_WD_MAX_SERVICES   8
#define ZGW_WD_CONF_DEFAULT   "/data/zgw/etc/services.conf"

enum zgw_wd_state {
    ZGW_WD_STOPPED = 0,
    ZGW_WD_STARTING, /* spawned, first heartbeat not seen yet */
    ZGW_WD_RUNNING,
    ZGW_WD_HUNG,     /* heartbeat missed: being killed        */
    ZGW_WD_EXITED,   /* died: restart pending                 */
};

struct zgw_wd_service {
    char name[24];
    int32_t pid;
    uint32_t state;        /* enum zgw_wd_state                          */
    uint32_t restarts;
    uint32_t last_beat_ms; /* ms since last heartbeat (0 = no heartbeat) */
};

struct zgw_wd_status {
    uint32_t count;
    uint32_t reserved;
    struct zgw_wd_service service[ZGW_WD_MAX_SERVICES];
};

static inline const char *zgw_wd_state_name(unsigned s)
{
    static const char *const n[] = {"stopped", "starting", "running", "hung", "exited"};
    return s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

#endif /* ZGW_WATCHDOG_H */
