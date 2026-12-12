/*
 * acl.c - per-bus access control for devc-vcan (config/vcan.acl).
 *
 * The table is read once at start-up, while devc-vcan is still root, and is
 * consulted on every open() of /dev/vcanN with the client's effective uid.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcan.h"

#define ACL_MAX 64

static struct {
    unsigned bus;
    uid_t uid;
    unsigned rights;
    char who[24];
} acl[ACL_MAX];
static unsigned acl_count;

int vcan_acl_load(const char *path)
{
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        perror(path);
        return -1;
    }
    char line[256];
    unsigned lineno = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash != NULL) {
            *hash = '\0';
        }
        unsigned bus;
        int uid;
        char rights[4], who[24] = "?";
        int n = sscanf(line, "%u %d %3s %23s", &bus, &uid, rights, who);
        if (n <= 0) {
            continue; /* blank or comment */
        }
        unsigned r = 0;
        for (const char *c = rights; n >= 3 && *c != '\0'; c++) {
            r |= *c == 'r' ? VCAN_ACL_READ : *c == 'w' ? VCAN_ACL_WRITE : 0x80;
        }
        if (n < 3 || uid <= 0 || bus >= vcan_bus_count() || r == 0 || (r & 0x80) != 0 ||
            acl_count == ACL_MAX) {
            fprintf(stderr, "%s:%u: bad entry (want: bus uid r|w|rw [name])\n", path, lineno);
            fclose(fp);
            return -1;
        }
        acl[acl_count].bus = bus;
        acl[acl_count].uid = (uid_t)uid;
        acl[acl_count].rights = r;
        snprintf(acl[acl_count].who, sizeof(acl[acl_count].who), "%s", who);
        acl_count++;
    }
    fclose(fp);
    return (int)acl_count;
}

unsigned vcan_acl_rights(unsigned bus, uid_t uid)
{
    if (uid == 0) {
        return VCAN_ACL_READ | VCAN_ACL_WRITE;
    }
    for (unsigned i = 0; i < acl_count; i++) {
        if (acl[i].bus == bus && acl[i].uid == uid) {
            return acl[i].rights;
        }
    }
    return 0;
}

const char *vcan_acl_who(uid_t uid)
{
    if (uid == 0) {
        return "root";
    }
    for (unsigned i = 0; i < acl_count; i++) {
        if (acl[i].uid == uid) {
            return acl[i].who;
        }
    }
    return "unknown";
}
