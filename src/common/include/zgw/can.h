/*
 * can.h - CAN frame format shared by devc-vcan, the gateway, the IDS and tools.
 *
 * Applications talk to a virtual CAN bus exactly like to a file:
 *
 *     int fd = open("/dev/vcan0", O_RDWR);
 *     struct zgw_can_frame f[16];
 *     ssize_t n = read(fd, f, sizeof(f));      // blocks until frames arrive
 *     write(fd, &f[0], sizeof(f[0]));          // transmit one frame
 *
 * Every read()/write() transfers whole frames.  A bus behaves like real CAN:
 * every frame written by one node is seen by every *other* node on that bus.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZGW_CAN_H
#define ZGW_CAN_H

#include <stdint.h>
#include <devctl.h>

/* ---- Frame as seen by applications on QNX ---------------------------------- */

#define ZGW_CAN_EFF_FLAG 0x80000000u /* id is a 29-bit extended identifier */
#define ZGW_CAN_SFF_MASK 0x000007FFu
#define ZGW_CAN_EFF_MASK 0x1FFFFFFFu
#define ZGW_CAN_MAX_DLC  8

struct zgw_can_frame {
    uint64_t ts_ns;   /* CLOCK_MONOTONIC time the frame entered the bus      */
    uint32_t id;      /* identifier, ZGW_CAN_EFF_FLAG set for 29-bit ids     */
    uint8_t dlc;      /* payload length 0..8                                 */
    uint8_t bus;      /* index of the bus it was received on (vcanN)         */
    uint8_t flags;    /* ZGW_CANF_*                                          */
    uint8_t reserved;
    uint8_t data[ZGW_CAN_MAX_DLC];
};
_Static_assert(sizeof(struct zgw_can_frame) == 24, "frame layout is ABI");

#define ZGW_CANF_FROM_NET 0x01 /* injected by the UDP feed (host replay/attack) */

static inline uint32_t zgw_can_id(const struct zgw_can_frame *f)
{
    return (f->id & ZGW_CAN_EFF_FLAG) ? (f->id & ZGW_CAN_EFF_MASK)
                                      : (f->id & ZGW_CAN_SFF_MASK);
}

/* ---- Bus naming ------------------------------------------------------------ */

#define ZGW_VCAN_MAX_BUSES 4
#define ZGW_VCAN_PATH_FMT  "/dev/vcan%u"

/* Logical role of each bus in the zonal architecture. */
enum zgw_bus {
    ZGW_BUS_CHASSIS = 0, /* front zone, safety domain: brakes, steering, speeds */
    ZGW_BUS_COMFORT = 1, /* comfort / infotainment: HVAC, audio, head unit     */
    ZGW_BUS_REAR = 2,    /* rear zone controller: brake lights, rear actuators */
};
#define ZGW_VCAN_DEFAULT_BUSES 3

/* ---- End-to-end protection (simplified AUTOSAR E2E style) ------------------ */
/*
 * Protected messages carry a 4-bit alive counter in byte 6 (low nibble) and a
 * checksum in byte 7.  A forged frame that doesn't know the scheme - or that
 * repeats an old counter - is detected by the IDS.
 */
#define ZGW_E2E_COUNTER_BYTE  6
#define ZGW_E2E_CHECKSUM_BYTE 7

static inline uint8_t zgw_e2e_checksum(uint32_t id, const uint8_t data[8])
{
    unsigned sum = (id & 0xFFu) + ((id >> 8) & 0xFFu);
    for (int i = 0; i < 7; i++) {
        sum += data[i];
    }
    return (uint8_t)((sum & 0xFFu) ^ 0xFFu);
}

/* ---- Network feed (host -> devc-vcan over UDP) ----------------------------- */
/*
 * The host replay and attack tools send datagrams to devc-vcan:
 *     struct zgw_wire_hdr  + count * struct zgw_wire_frame
 * All multi-byte fields are big-endian (network order).
 */
#define ZGW_WIRE_PORT    29536
#define ZGW_WIRE_MAGIC   0x5A47 /* "ZG" */
#define ZGW_WIRE_VERSION 1
#define ZGW_WIRE_MAX_FRAMES 64

struct zgw_wire_hdr {
    uint16_t magic;   /* ZGW_WIRE_MAGIC        */
    uint8_t version;  /* ZGW_WIRE_VERSION      */
    uint8_t count;    /* frames that follow    */
};

struct zgw_wire_frame {
    uint32_t id;      /* with ZGW_CAN_EFF_FLAG */
    uint8_t bus;
    uint8_t dlc;
    uint8_t flags;
    uint8_t reserved;
    uint8_t data[ZGW_CAN_MAX_DLC];
};
_Static_assert(sizeof(struct zgw_wire_hdr) == 4, "wire layout");
_Static_assert(sizeof(struct zgw_wire_frame) == 16, "wire layout");

/* ---- devctl() interface of /dev/vcanN -------------------------------------- */

struct zgw_vcan_stats {
    uint64_t frames_total;    /* frames that entered this bus              */
    uint64_t frames_from_net; /* ...of which came from the UDP feed        */
    uint64_t overruns;        /* frames lost by slow readers               */
    uint32_t readers;         /* open file descriptors                     */
    uint32_t blocked_readers; /* readers currently waiting in read()       */
    uint32_t ring_size;       /* frames buffered per bus                   */
    uint32_t reserved;
};

/* devctl(fd, ZGW_DCMD_VCAN_GET_STATS, &stats, sizeof(stats), NULL) */
#define ZGW_DCMD_VCAN_GET_STATS __DIOF(_DCMD_MISC, 0x60, struct zgw_vcan_stats)
/* devctl(fd, ZGW_DCMD_VCAN_FLUSH, NULL, 0, NULL): skip all pending frames */
#define ZGW_DCMD_VCAN_FLUSH __DION(_DCMD_MISC, 0x61)

#endif /* ZGW_CAN_H */
