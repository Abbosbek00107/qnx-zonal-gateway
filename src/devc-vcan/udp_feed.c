/*
 * udp_feed.c - network ingress for devc-vcan.
 *
 * Plays the role of the CAN controller's receive interrupt: a dedicated thread
 * waits for datagrams from the host tools (host/replay, host/attack) and puts
 * the frames on the addressed bus.  Its priority is set independently of the
 * resource-manager thread so that bus ingress keeps up even when the system is
 * loaded - the same reason real drivers run their IST at a high priority.
 *
 * Datagram format: struct zgw_wire_hdr + count * struct zgw_wire_frame
 * (big-endian, see zgw/can.h).  Malformed datagrams are counted and dropped.
 *
 * The feed stands for the physical CAN wire (the host tools are the other ECUs
 * and the attacker with a bus tap), so it must not become a side door for
 * processes on this target: the bus ACL is enforced on open(), and a local
 * process that could simply sendto() this port would get around it. Only
 * datagrams from one configured sender address (the host, -s) are accepted;
 * anything else - loopback, the target's own addresses, other peers - is
 * counted and dropped.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "vcan.h"

static uint64_t bad_datagrams, foreign_datagrams;
static struct in_addr allowed_src; /* INADDR_ANY = accept every sender */

static size_t decode(const uint8_t *buf, size_t len, struct zgw_can_frame *out)
{
    struct zgw_wire_hdr hdr;
    if (len < sizeof(hdr)) {
        return 0;
    }
    memcpy(&hdr, buf, sizeof(hdr));
    if (ntohs(hdr.magic) != ZGW_WIRE_MAGIC || hdr.version != ZGW_WIRE_VERSION ||
        hdr.count == 0 || hdr.count > ZGW_WIRE_MAX_FRAMES ||
        len != sizeof(hdr) + hdr.count * sizeof(struct zgw_wire_frame)) {
        return 0;
    }

    const uint8_t *p = buf + sizeof(hdr);
    size_t n = 0;
    for (unsigned i = 0; i < hdr.count; i++, p += sizeof(struct zgw_wire_frame)) {
        struct zgw_wire_frame w;
        memcpy(&w, p, sizeof(w));
        if (w.dlc > ZGW_CAN_MAX_DLC || w.bus >= vcan_bus_count()) {
            return 0; /* reject the whole datagram */
        }
        struct zgw_can_frame *f = &out[n++];
        memset(f, 0, sizeof(*f));
        f->id = ntohl(w.id);
        f->bus = w.bus;
        f->dlc = w.dlc;
        f->flags = ZGW_CANF_FROM_NET;
        memcpy(f->data, w.data, w.dlc);
    }
    return n;
}

static void *udp_thread(void *arg)
{
    int sock = (int)(intptr_t)arg;
    uint8_t buf[sizeof(struct zgw_wire_hdr) +
                ZGW_WIRE_MAX_FRAMES * sizeof(struct zgw_wire_frame) + 1];
    struct zgw_can_frame frames[ZGW_WIRE_MAX_FRAMES];

    for (;;) {
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
        if (len < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("udp-feed: recv");
            return NULL;
        }
        if (allowed_src.s_addr != htonl(INADDR_ANY) && from.sin_addr.s_addr != allowed_src.s_addr) {
            if (foreign_datagrams++ % 1000 == 0) { /* first one, then every 1000th */
                char a[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &from.sin_addr, a, sizeof(a));
                fprintf(stderr, "devc-vcan: DENIED udp feed datagram from %s (only the host may "
                                "inject, %llu refused)\n", a,
                        (unsigned long long)foreign_datagrams);
            }
            continue;
        }
        size_t n = decode(buf, (size_t)len, frames);
        if (n == 0) {
            bad_datagrams++;
            continue;
        }
        vcan_inject_from_net(frames, n);
    }
}

int vcan_udp_start(uint16_t port, int priority, const char *source)
{
    if (strcmp(source, "any") == 0) {
        allowed_src.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, source, &allowed_src) != 1) {
        fprintf(stderr, "udp-feed: bad sender address %s\n", source);
        return -1;
    }
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == -1) {
        perror("udp-feed: socket");
        return -1;
    }
    int rcvbuf = 256 * 1024; /* absorb bursts from the replay tool */
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("udp-feed: bind");
        close(sock);
        return -1;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (priority > 0) {
        struct sched_param sp = {.sched_priority = priority};
        pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
        pthread_attr_setschedparam(&attr, &sp);
    }
    pthread_t tid;
    int err = pthread_create(&tid, &attr, udp_thread, (void *)(intptr_t)sock);
    pthread_attr_destroy(&attr);
    if (err != EOK) {
        fprintf(stderr, "udp-feed: pthread_create: %s\n", strerror(err));
        close(sock);
        return -1;
    }
    pthread_setname_np(tid, "udp-feed");
    return 0;
}
