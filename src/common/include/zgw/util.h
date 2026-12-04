/*
 * util.h - small helpers shared by all components (src/common/util.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_UTIL_H
#define ZGW_UTIL_H

#include <stddef.h>
#include <stdint.h>

#include "zgw/can.h"

/* Switch the calling thread to SCHED_FIFO at `priority` (0 = leave as is).
 * Returns 0 or an errno value. */
int zgw_set_fifo_priority(int priority);

/* open("/dev/vcanN", flags); returns fd or -1 with errno set. */
int zgw_vcan_open(unsigned bus, int flags);

/* Parse "123#11223344" / "18DAF110#..." (cansend syntax). Returns 0 on success. */
int zgw_parse_frame(const char *text, struct zgw_can_frame *out);

/* Format "  123  [8]  11 22 33 44 55 66 77 88" into buf. */
void zgw_format_frame(const struct zgw_can_frame *f, char *buf, size_t len);

/* Name the calling thread (shows up in `pidin threads`). */
void zgw_name_thread(const char *name);

#endif /* ZGW_UTIL_H */
