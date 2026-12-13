/*
 * devc-vcan - virtual CAN bus driver (resource manager) for QNX 8.0.
 *
 * Serves /dev/vcan0 .. /dev/vcanN-1.  Each path is one CAN bus.  Applications
 * use plain POSIX calls; see zgw/can.h for the frame format.
 *
 *   open()   -> checked against config/vcan.acl with the caller's uid, then
 *               a new "node" on the bus with its own read position
 *   write()  -> frames are timestamped and broadcast to every other node
 *   read()   -> returns buffered frames, or BLOCKS until a frame arrives
 *   devctl() -> statistics, flush
 *
 * How a blocking read works in a QNX resource manager
 * ---------------------------------------------------
 * A client's read() is a MsgSend() to us; the client stays REPLY-blocked until
 * we MsgReply().  If no frame is available we simply do not reply yet: we
 * remember the client's receive id (rcvid) in its OCB and return
 * _RESMGR_NOREPLY.  Our thread is then free to serve other clients.  When a
 * frame arrives (from write() or the UDP feed) we MsgReply() to every waiting
 * reader.  No polling, no extra threads per client.
 *
 * If a blocked client gets a signal (Ctrl-C) the kernel sends us an *unblock*
 * pulse and we answer that client with EINTR (vcan_io_unblock).
 *
 * QNX-specific APIs used:
 *   dispatch_create(), resmgr_attach(), dispatch_block(), dispatch_handler(),
 *   iofunc_func_init(), iofunc_attr_init(), custom OCB via iofunc_funcs_t,
 *   iofunc_read_verify(), iofunc_write_verify(), resmgr_msgget(),
 *   MsgReply()/MsgReplyv()/MsgError(), _RESMGR_NOREPLY, io_unblock, io_devctl
 *
 * Access control
 * --------------
 * The bus nodes are mode 0600 root, and our own open handler (vcan_open)
 * decides: it asks the kernel who the client is (ConnectClientInfo -> euid)
 * and looks up which rights that service holds on this bus. A compromised
 * zgw-hmi-bridge (Android's door) cannot even open the chassis bus: EACCES,
 * logged here. After attaching, devc-vcan itself drops root (zgw_drop_root).
 *
 * Usage:  devc-vcan [-n buses] [-r ring_frames] [-u udp_port] [-p udp_prio] [-s sender] [-a acl]
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

/* We extend the standard attribute and OCB structures with our own fields.
 * The iofunc layer must be told the real type names BEFORE <sys/iofunc.h> is
 * included (and <sys/iofunc.h> must precede <sys/dispatch.h>). */
struct vcan_bus;
struct vcan_ocb;
#define IOFUNC_ATTR_T struct vcan_bus
#define IOFUNC_OCB_T  struct vcan_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>

#include "zgw/can.h"
#include "zgw/privilege.h"
#include "zgw/zgw.h"
#include "vcan.h"

#define VCAN_DEFAULT_BUSES ZGW_VCAN_DEFAULT_BUSES
#define VCAN_DEFAULT_RING  1024
#define VCAN_REPLY_MAX     256 /* frames returned by one read() at most */

#define FRAME_SIZE sizeof(struct zgw_can_frame)

/* One bus = one path name = one attribute structure. */
struct vcan_bus {
    iofunc_attr_t attr; /* MUST be first: the iofunc layer uses this part */
    unsigned index;
    struct zgw_can_frame *ring; /* last ring_size frames                         */
    const void **origin;        /* OCB that wrote each slot (NULL = network)     */
    uint64_t head;              /* sequence number of the next frame to store    */
    struct vcan_ocb *ocbs;      /* every open file descriptor on this bus        */
    struct zgw_vcan_stats stats;
    unsigned denied; /* open() refused by the ACL */
};

/* One OCB per open(): this node's view of the bus. */
struct vcan_ocb {
    iofunc_ocb_t hdr; /* MUST be first */
    struct vcan_ocb *next;
    uint64_t next_seq;  /* sequence number of the next frame to deliver  */
    int pending_rcvid;  /* client blocked in read(), or -1               */
    size_t pending_max; /* how many frames that read() asked for         */
};

static struct vcan_bus buses[ZGW_VCAN_MAX_BUSES];
static unsigned bus_count = VCAN_DEFAULT_BUSES;
static uint32_t ring_size = VCAN_DEFAULT_RING; /* power of two */

/* Protects every bus and OCB list.  The resource-manager thread and the UDP
 * ingress thread both touch them. */
static pthread_mutex_t vcan_lock = PTHREAD_MUTEX_INITIALIZER;

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;

/* ===========================================================================
 *  OCB life cycle: called by the iofunc layer on open() and final close()
 * =========================================================================== */

static struct vcan_ocb *vcan_ocb_calloc(resmgr_context_t *ctp, struct vcan_bus *bus)
{
    (void)ctp;
    struct vcan_ocb *ocb = calloc(1, sizeof(*ocb));
    if (ocb == NULL) {
        return NULL;
    }
    ocb->pending_rcvid = -1;

    pthread_mutex_lock(&vcan_lock);
    ocb->next_seq = bus->head; /* a new node only sees frames from now on */
    ocb->next = bus->ocbs;
    bus->ocbs = ocb;
    bus->stats.readers++;
    pthread_mutex_unlock(&vcan_lock);
    return ocb;
}

static void vcan_ocb_free(struct vcan_ocb *ocb)
{
    struct vcan_bus *bus = ocb->hdr.attr;

    pthread_mutex_lock(&vcan_lock);
    for (struct vcan_ocb **pp = &bus->ocbs; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == ocb) {
            *pp = ocb->next;
            break;
        }
    }
    bus->stats.readers--;
    pthread_mutex_unlock(&vcan_lock);
    free(ocb);
}

static iofunc_funcs_t ocb_funcs = {
    .nfuncs = 2, /* we only provide the first two hooks */
    .ocb_calloc = vcan_ocb_calloc,
    .ocb_free = vcan_ocb_free,
};
static iofunc_mount_t vcan_mount = {.funcs = &ocb_funcs};

/* ===========================================================================
 *  Bus core (caller holds vcan_lock)
 * =========================================================================== */

/*
 * Reply to `rcvid` with up to `max` frames that `ocb` has not seen yet.
 * Frames the node wrote itself are skipped (like a real CAN controller).
 * Returns the number of frames sent; 0 means nothing was sent (no reply).
 */
static size_t deliver(struct vcan_bus *bus, struct vcan_ocb *ocb, int rcvid, size_t max)
{
    struct zgw_can_frame out[VCAN_REPLY_MAX];
    uint64_t oldest = bus->head > ring_size ? bus->head - ring_size : 0;

    if (ocb->next_seq < oldest) { /* reader was too slow, frames were overwritten */
        bus->stats.overruns += oldest - ocb->next_seq;
        ocb->next_seq = oldest;
    }
    if (max > VCAN_REPLY_MAX) {
        max = VCAN_REPLY_MAX;
    }

    size_t n = 0;
    while (ocb->next_seq < bus->head && n < max) {
        uint32_t slot = (uint32_t)(ocb->next_seq & (ring_size - 1));
        ocb->next_seq++;
        if (bus->origin[slot] != ocb) {
            out[n++] = bus->ring[slot];
        }
    }
    if (n > 0) {
        /* The reply status becomes read()'s return value: bytes transferred. */
        MsgReply(rcvid, (long)(n * FRAME_SIZE), out, n * FRAME_SIZE);
    }
    return n;
}

/* Append frames to a bus and wake every reader blocked on it. */
static void bus_push(struct vcan_bus *bus, const struct zgw_can_frame *frames,
                     size_t count, const struct vcan_ocb *writer)
{
    uint64_t now = zgw_now_ns();

    for (size_t i = 0; i < count; i++) {
        uint32_t slot = (uint32_t)(bus->head & (ring_size - 1));
        bus->ring[slot] = frames[i];
        bus->ring[slot].ts_ns = now;
        bus->ring[slot].bus = (uint8_t)bus->index;
        bus->origin[slot] = writer;
        bus->head++;
        bus->stats.frames_total++;
        if (frames[i].flags & ZGW_CANF_FROM_NET) {
            bus->stats.frames_from_net++;
        }
    }

    for (struct vcan_ocb *o = bus->ocbs; o != NULL; o = o->next) {
        if (o->pending_rcvid != -1 && deliver(bus, o, o->pending_rcvid, o->pending_max) > 0) {
            o->pending_rcvid = -1;
            bus->stats.blocked_readers--;
        }
    }
}

/* ===========================================================================
 *  Entry points used by udp_feed.c
 * =========================================================================== */

unsigned vcan_bus_count(void)
{
    return bus_count;
}

void vcan_inject_from_net(const struct zgw_can_frame *frames, size_t count)
{
    pthread_mutex_lock(&vcan_lock);
    for (size_t i = 0; i < count; i++) {
        if (frames[i].bus < bus_count) {
            bus_push(&buses[frames[i].bus], &frames[i], 1, NULL);
        }
    }
    pthread_mutex_unlock(&vcan_lock);
}

/* ===========================================================================
 *  I/O message handlers
 * =========================================================================== */

static int vcan_io_read(resmgr_context_t *ctp, io_read_t *msg, struct vcan_ocb *ocb)
{
    int nonblock = 0;
    int status = iofunc_read_verify(ctp, msg, &ocb->hdr, &nonblock);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t max = _IO_READ_GET_NBYTES(msg) / FRAME_SIZE;
    if (max == 0) {
        return EINVAL; /* buffer smaller than one frame */
    }

    struct vcan_bus *bus = ocb->hdr.attr;
    pthread_mutex_lock(&vcan_lock);
    if (deliver(bus, ocb, ctp->rcvid, max) > 0) {
        status = _RESMGR_NOREPLY; /* deliver() already replied */
    } else if (nonblock) {
        status = EAGAIN;
    } else if (ocb->pending_rcvid != -1) {
        status = EBUSY; /* two threads reading one fd at once */
    } else {
        /* Nothing to read: park the client.  bus_push() will reply later. */
        ocb->pending_rcvid = ctp->rcvid;
        ocb->pending_max = max;
        bus->stats.blocked_readers++;
        status = _RESMGR_NOREPLY;
    }
    pthread_mutex_unlock(&vcan_lock);
    return status;
}

static int vcan_io_write(resmgr_context_t *ctp, io_write_t *msg, struct vcan_ocb *ocb)
{
    int status = iofunc_write_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes == 0 || nbytes % FRAME_SIZE != 0) {
        return EINVAL; /* only whole frames */
    }

    struct vcan_bus *bus = ocb->hdr.attr;
    struct zgw_can_frame chunk[64];
    size_t done = 0;
    while (done < nbytes) {
        size_t len = nbytes - done;
        if (len > sizeof(chunk)) {
            len = sizeof(chunk);
        }
        /* Frames follow the io_write_t header; fetch them from the client. */
        if (resmgr_msgget(ctp, chunk, len, sizeof(msg->i) + done) != (ssize_t)len) {
            return EFAULT;
        }
        size_t n = len / FRAME_SIZE;
        for (size_t i = 0; i < n; i++) {
            if (chunk[i].dlc > ZGW_CAN_MAX_DLC) {
                return EINVAL;
            }
            chunk[i].flags &= (uint8_t)~ZGW_CANF_FROM_NET; /* local nodes can't fake it */
        }
        pthread_mutex_lock(&vcan_lock);
        bus_push(bus, chunk, n, ocb);
        pthread_mutex_unlock(&vcan_lock);
        done += len;
    }

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    ocb->hdr.attr->attr.flags |= IOFUNC_ATTR_MTIME;
    return EOK;
}

/* A client blocked in our read() was hit by a signal or timeout. */
static int vcan_io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, struct vcan_ocb *ocb)
{
    int rcvid = msg->value.sival_int;
    struct vcan_bus *bus = ocb->hdr.attr;

    pthread_mutex_lock(&vcan_lock);
    int was_pending = (ocb->pending_rcvid == rcvid);
    if (was_pending) {
        ocb->pending_rcvid = -1;
        bus->stats.blocked_readers--;
        MsgError(rcvid, EINTR);
    }
    pthread_mutex_unlock(&vcan_lock);

    return was_pending ? _RESMGR_NOREPLY : iofunc_unblock_default(ctp, msg, &ocb->hdr);
}

/* Last close() of an OCB (also sent by the kernel when a client dies). */
static int vcan_io_close_ocb(resmgr_context_t *ctp, void *reserved, struct vcan_ocb *ocb)
{
    pthread_mutex_lock(&vcan_lock);
    if (ocb->pending_rcvid != -1) {
        MsgError(ocb->pending_rcvid, EBADF);
        ocb->pending_rcvid = -1;
        ocb->hdr.attr->stats.blocked_readers--;
    }
    pthread_mutex_unlock(&vcan_lock);
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr); /* -> vcan_ocb_free */
}

static int vcan_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, struct vcan_ocb *ocb)
{
    /* Generic commands (DCMD_ALL_GETFLAGS, ...) are handled by the library. */
    int status = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    struct vcan_bus *bus = ocb->hdr.attr;
    switch (msg->i.dcmd) {
    case ZGW_DCMD_VCAN_GET_STATS: {
        struct zgw_vcan_stats st;
        pthread_mutex_lock(&vcan_lock);
        st = bus->stats;
        pthread_mutex_unlock(&vcan_lock);
        st.ring_size = ring_size;

        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.nbytes = sizeof(st);
        iov_t iov[2];
        SETIOV(&iov[0], &msg->o, sizeof(msg->o));
        SETIOV(&iov[1], &st, sizeof(st));
        MsgReplyv(ctp->rcvid, EOK, iov, 2);
        return _RESMGR_NOREPLY;
    }
    case ZGW_DCMD_VCAN_FLUSH:
        pthread_mutex_lock(&vcan_lock);
        ocb->next_seq = bus->head;
        pthread_mutex_unlock(&vcan_lock);
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    default:
        return ENOTTY;
    }
}

/* ===========================================================================
 *  open(): access control
 * =========================================================================== */

static int vcan_open(resmgr_context_t *ctp, io_open_t *msg, struct vcan_bus *bus, void *extra)
{
    (void)extra;
    struct _client_info info;
    if (ConnectClientInfo(ctp->info.scoid, &info, 0) == -1) {
        return errno;
    }
    uid_t uid = info.cred.euid;
    unsigned want = msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR);
    unsigned have = vcan_acl_rights(bus->index, uid);
    if ((want & ~have) != 0) {
        static const char *const how[] = {"-", "r", "w", "rw"};
        pthread_mutex_lock(&vcan_lock);
        unsigned n = ++bus->denied;
        pthread_mutex_unlock(&vcan_lock);
        fprintf(stderr,
                "devc-vcan: DENIED /dev/vcan%u open(%s) by pid %d uid %d (%s): policy allows "
                "'%s' (%u refused on this bus)\n",
                bus->index, how[want], (int)info.pid, (int)uid, vcan_acl_who(uid), how[have], n);
        return EACCES;
    }
    /* Allowed: attach the OCB directly. The mode bits (0600 root) are not
     * consulted for non-root clients; the ACL above is the only gate. */
    iofunc_attr_lock(&bus->attr);
    int status = iofunc_ocb_attach(ctp, msg, NULL, &bus->attr, NULL);
    iofunc_attr_unlock(&bus->attr);
    return status;
}

/* ===========================================================================
 *  Start-up
 * =========================================================================== */

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-n buses] [-r ring_frames] [-u udp_port] [-p udp_prio] [-s sender] [-a acl]\n"
            "  -n  number of buses /dev/vcan0..N-1 (1-%d, default %d)\n"
            "  -r  frames buffered per bus, power of two (default %d)\n"
            "  -u  UDP port for the host replay feed (default %d, 0 = off)\n"
            "  -p  SCHED_FIFO priority of the UDP ingress thread (default 0 = inherit)\n"
            "  -s  only sender address accepted on the UDP feed (default %s, any = all)\n"
            "  -a  access control list (default %s)\n",
            prog, ZGW_VCAN_MAX_BUSES, VCAN_DEFAULT_BUSES, VCAN_DEFAULT_RING, ZGW_WIRE_PORT,
            VCAN_UDP_SENDER, VCAN_ACL_DEFAULT);
}

int main(int argc, char **argv)
{
    int udp_port = ZGW_WIRE_PORT;
    int udp_prio = 0;
    const char *acl_path = VCAN_ACL_DEFAULT;
    const char *udp_sender = VCAN_UDP_SENDER;
    int opt;

    while ((opt = getopt(argc, argv, "n:r:u:p:s:a:h")) != -1) {
        switch (opt) {
        case 'n': bus_count = (unsigned)atoi(optarg); break;
        case 'r': ring_size = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 'u': udp_port = atoi(optarg); break;
        case 'p': udp_prio = atoi(optarg); break;
        case 'a': acl_path = optarg; break;
        case 's': udp_sender = optarg; break;
        default: usage(argv[0]); return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (bus_count < 1 || bus_count > ZGW_VCAN_MAX_BUSES || ring_size < 16 ||
        (ring_size & (ring_size - 1)) != 0 || udp_port < 0 || udp_port > 65535) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    int acl_entries = vcan_acl_load(acl_path);
    if (acl_entries < 0) {
        return EXIT_FAILURE; /* no policy, no bus */
    }

    /* 1. Channel + dispatch structure. */
    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    /* 2. Default handlers, then ours. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS,
                     &io_funcs);
    io_funcs.read = vcan_io_read;
    io_funcs.write = vcan_io_write;
    io_funcs.unblock = vcan_io_unblock;
    io_funcs.close_ocb = vcan_io_close_ocb;
    io_funcs.devctl = vcan_io_devctl;
    connect_funcs.open = vcan_open;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 2;
    rattr.msg_max_size = 4096;

    /* 3. One path name per bus, all served by this single process. */
    for (unsigned i = 0; i < bus_count; i++) {
        struct vcan_bus *bus = &buses[i];
        bus->index = i;
        bus->ring = calloc(ring_size, FRAME_SIZE);
        bus->origin = calloc(ring_size, sizeof(*bus->origin));
        if (bus->ring == NULL || bus->origin == NULL) {
            perror("calloc");
            return EXIT_FAILURE;
        }
        iofunc_attr_init(&bus->attr, S_IFCHR | 0600, NULL, NULL);
        bus->attr.mount = &vcan_mount; /* -> our OCB allocator */

        char path[32];
        snprintf(path, sizeof(path), ZGW_VCAN_PATH_FMT, i);
        if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs, &io_funcs,
                          bus) == -1) {
            fprintf(stderr, "resmgr_attach %s: %s (are you root?)\n", path,
                    strerror(errno));
            return EXIT_FAILURE;
        }
    }

    /* 4. Network ingress for the host replay / attack tools. */
    if (udp_port != 0 && vcan_udp_start((uint16_t)udp_port, udp_prio, udp_sender) != 0) {
        return EXIT_FAILURE;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("dispatch_context_alloc");
        return EXIT_FAILURE;
    }

    printf("devc-vcan %s: %u bus(es) /dev/vcan0..%u, ring %u frames, udp %d from %s, acl %s "
           "(%d rules)\n",
           ZGW_VERSION, bus_count, bus_count - 1, ring_size, udp_port, udp_sender, acl_path,
           acl_entries);

    /* Path names attached, socket bound: root is no longer needed. */
    zgw_drop_root("devc-vcan", ZGW_UID_VCAN);

    /* 5. Message loop. */
    for (;;) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("dispatch_block");
            return EXIT_FAILURE;
        }
        dispatch_handler(ctp);
    }
}
