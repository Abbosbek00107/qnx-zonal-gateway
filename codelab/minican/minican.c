/*
 * minican.c - a tiny virtual CAN bus as a QNX 8.0 resource manager.
 *
 * Companion code of the codelab "Build a virtual CAN bus driver on QNX 8.0"
 * (codelab/qnx-can-resource-manager.md). It is a teaching-sized version of
 * devc-vcan from the QNX Zonal Gateway project.
 *
 *   echo 123#DEADBEEF > /dev/minican     send one frame (text, cansend syntax)
 *   cat /dev/minican                     print frames; blocks until one arrives
 *
 * Every open() is a node on the bus with its own read position. A read with
 * nothing to return is not answered until a frame arrives: the client stays
 * blocked in the kernel and this server stays free (deferred reply).
 *
 * Options:
 *   -a uid:r|w|rw   allow a non-root uid to read and/or write (repeatable)
 *   -u uid          after start-up, drop root and run as this uid
 *
 * Build:  qcc -Vgcc_ntox86_64 -Wall -o minican minican.c
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <grp.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/stat.h>

/* Step 3: our own attribute (one per device) and OCB (one per open()).
 * Tell the iofunc layer their names BEFORE including <sys/iofunc.h>. */
struct bus;
struct node;
#define IOFUNC_ATTR_T struct bus
#define IOFUNC_OCB_T  struct node
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#define RING      64 /* frames kept on the bus                        */
#define FRAME_MAX 32 /* "1FFFFFFF#0011223344556677\n" + NUL fits      */
#define ACL_MAX   16

struct bus {
    iofunc_attr_t attr; /* MUST be first */
    char ring[RING][FRAME_MAX];
    unsigned long long head; /* sequence number of the next frame */
    struct node *nodes;      /* every open file descriptor        */
};

struct node {
    iofunc_ocb_t hdr; /* MUST be first */
    struct node *next;
    unsigned long long seq; /* next frame this node will read          */
    int waiting_rcvid;      /* client blocked in read(), or -1         */
    size_t waiting_max;     /* size of that client's buffer            */
};

static struct bus bus;
static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;

static struct {
    uid_t uid;
    unsigned rights; /* _IO_FLAG_RD | _IO_FLAG_WR */
} acl[ACL_MAX];
static unsigned acl_count;

/* ---------------------------------------------------------------------------
 * Step 3: OCB life cycle. The iofunc layer calls these on open() and on the
 * last close(); we keep a list so a write can find every reader.
 * We run a single-threaded server, so no locking is needed.
 * ------------------------------------------------------------------------- */
static struct node *node_calloc(resmgr_context_t *ctp, struct bus *b)
{
    (void)ctp;
    struct node *n = calloc(1, sizeof(*n));
    if (n == NULL) {
        return NULL;
    }
    n->seq = b->head; /* a new node sees frames from now on */
    n->waiting_rcvid = -1;
    n->next = b->nodes;
    b->nodes = n;
    return n;
}

static void node_free(struct node *n)
{
    for (struct node **p = &bus.nodes; *p != NULL; p = &(*p)->next) {
        if (*p == n) {
            *p = n->next;
            break;
        }
    }
    free(n);
}

static iofunc_funcs_t node_funcs = {
    .nfuncs = 2, /* we provide the first two hooks only */
    .ocb_calloc = node_calloc,
    .ocb_free = node_free,
};
static iofunc_mount_t bus_mount = {.funcs = &node_funcs};

/* ---------------------------------------------------------------------------
 * Step 4: the bus. collect() copies the frames a node has not read yet.
 * ------------------------------------------------------------------------- */
static size_t collect(struct node *n, char *buf, size_t max)
{
    size_t len = 0;
    if (bus.head - n->seq > RING) {
        n->seq = bus.head - RING; /* reader too slow: oldest frames are gone */
    }
    while (n->seq < bus.head) {
        const char *f = bus.ring[n->seq % RING];
        size_t flen = strlen(f);
        if (len + flen > max) {
            break;
        }
        memcpy(buf + len, f, flen);
        len += flen;
        n->seq++;
    }
    return len;
}

/* "123#DEADBEEF": 1-8 hex digit id, '#', 0-8 bytes as hex pairs. */
static int frame_valid(const char *s)
{
    const char *hash = strchr(s, '#');
    if (hash == NULL || hash == s || hash - s > 8) {
        return 0;
    }
    for (const char *p = s; p < hash; p++) {
        if (!isxdigit((unsigned char)*p)) {
            return 0;
        }
    }
    size_t data = strlen(hash + 1);
    if (data % 2 != 0 || data > 16) {
        return 0;
    }
    for (const char *p = hash + 1; *p != '\0'; p++) {
        if (!isxdigit((unsigned char)*p)) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * Step 4: write() - one frame per write, then wake every blocked reader.
 * ------------------------------------------------------------------------- */
static int io_write(resmgr_context_t *ctp, io_write_t *msg, struct node *n)
{
    int status = iofunc_write_verify(ctp, msg, &n->hdr, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char text[FRAME_MAX];
    if (nbytes == 0 || nbytes > FRAME_MAX - 2) {
        return EINVAL;
    }
    /* The data follows the io_write_t header in the client's message. */
    if (resmgr_msgget(ctp, text, nbytes, sizeof(msg->i)) != (ssize_t)nbytes) {
        return EFAULT;
    }
    text[nbytes] = '\0';
    if (text[nbytes - 1] == '\n') {
        text[nbytes - 1] = '\0';
    }
    if (!frame_valid(text)) {
        return EINVAL;
    }
    snprintf(bus.ring[bus.head % RING], FRAME_MAX, "%.*s\n", FRAME_MAX - 2, text);
    bus.head++;

    /* Step 5: answer every reader that is parked in read(). */
    for (struct node *r = bus.nodes; r != NULL; r = r->next) {
        if (r->waiting_rcvid != -1) {
            char buf[RING * FRAME_MAX];
            size_t len = collect(r, buf, r->waiting_max);
            if (len > 0) {
                MsgReply(r->waiting_rcvid, (long)len, buf, len);
                r->waiting_rcvid = -1;
            }
        }
    }

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

/* ---------------------------------------------------------------------------
 * Step 5: read() - return what is there, or park the client (deferred reply).
 * ------------------------------------------------------------------------- */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, struct node *n)
{
    int status = iofunc_read_verify(ctp, msg, &n->hdr, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t max = _IO_READ_GET_NBYTES(msg);
    char buf[RING * FRAME_MAX];
    if (max > sizeof(buf)) {
        max = sizeof(buf);
    }
    if (max < FRAME_MAX) {
        return EINVAL; /* buffer too small for one frame */
    }

    size_t len = collect(n, buf, max);
    if (len > 0) {
        MsgReply(ctp->rcvid, (long)len, buf, len);
        return _RESMGR_NOREPLY; /* we replied ourselves */
    }
    if (n->hdr.ioflag & O_NONBLOCK) {
        return EAGAIN;
    }
    if (n->waiting_rcvid != -1) {
        return EBUSY; /* two threads reading one fd at once */
    }
    /* Nothing to read: remember who is waiting and do NOT reply.
     * The client stays REPLY-blocked; io_write() will answer it. */
    n->waiting_rcvid = ctp->rcvid;
    n->waiting_max = max;
    return _RESMGR_NOREPLY;
}

/* Step 5: a parked reader got a signal (Ctrl-C) - release it with EINTR. */
static int io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, struct node *n)
{
    int rcvid = msg->value.sival_int;
    if (n->waiting_rcvid == rcvid) {
        n->waiting_rcvid = -1;
        MsgError(rcvid, EINTR);
        return _RESMGR_NOREPLY;
    }
    return iofunc_unblock_default(ctp, msg, &n->hdr);
}

/* Last close() of a node (also sent by the kernel when a client dies). */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, struct node *n)
{
    if (n->waiting_rcvid != -1) {
        MsgError(n->waiting_rcvid, EBADF);
        n->waiting_rcvid = -1;
    }
    return iofunc_close_ocb_default(ctp, reserved, &n->hdr); /* -> node_free */
}

/* ---------------------------------------------------------------------------
 * Step 6: access control in open(), by the caller's effective uid.
 * ------------------------------------------------------------------------- */
static int io_open(resmgr_context_t *ctp, io_open_t *msg, struct bus *b, void *extra)
{
    (void)extra;
    struct _client_info info;
    if (ConnectClientInfo(ctp->info.scoid, &info, 0) == -1) {
        return errno;
    }
    uid_t uid = info.cred.euid;
    unsigned want = msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR);
    unsigned have = 0;
    if (uid == 0) {
        have = _IO_FLAG_RD | _IO_FLAG_WR;
    }
    for (unsigned i = 0; i < acl_count; i++) {
        if (acl[i].uid == uid) {
            have = acl[i].rights;
        }
    }
    if ((want & ~have) != 0) {
        fprintf(stderr, "minican: DENIED open(%s%s) by pid %d uid %d\n",
                want & _IO_FLAG_RD ? "r" : "", want & _IO_FLAG_WR ? "w" : "",
                (int)info.pid, (int)uid);
        return EACCES;
    }
    /* Allowed: create the OCB without the usual mode-bit check. */
    iofunc_attr_lock(&b->attr);
    int status = iofunc_ocb_attach(ctp, msg, NULL, &b->attr, NULL);
    iofunc_attr_unlock(&b->attr);
    return status;
}

/* ---------------------------------------------------------------------------
 * Step 7: leave root. Keep nothing system-wide, lock it, change uid.
 * ------------------------------------------------------------------------- */
static void drop_root(uid_t uid)
{
    const unsigned gone = PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY |
                          PROCMGR_AOP_LOCK;
    if (procmgr_ability(0,
                        gone | PROCMGR_AID_PATHSPACE, gone | PROCMGR_AID_SPAWN,
                        gone | PROCMGR_AID_FORK, gone | PROCMGR_AID_IO,
                        gone | PROCMGR_AID_INTERRUPT, gone | PROCMGR_AID_MEM_PHYS,
                        gone | PROCMGR_AID_REBOOT, gone | PROCMGR_AID_CLOCKSET,
                        PROCMGR_AID_EOL) != EOK ||
        setgroups(0, NULL) != 0 || setgid((gid_t)uid) != 0 || setuid(uid) != 0) {
        perror("minican: drop root");
        exit(EXIT_FAILURE);
    }
    if (setuid(0) == 0) { /* there must be no way back */
        fprintf(stderr, "minican: still able to become root, refusing to run\n");
        exit(EXIT_FAILURE);
    }
    printf("minican: running as uid %d, root abilities denied and locked\n", (int)uid);
}

int main(int argc, char **argv)
{
    int run_as = -1;
    int opt;
    while ((opt = getopt(argc, argv, "a:u:")) != -1) {
        if (opt == 'u') {
            run_as = atoi(optarg);
            continue;
        }
        char rights[4] = "";
        int uid;
        if (opt != 'a' || acl_count == ACL_MAX ||
            sscanf(optarg, "%d:%3s", &uid, rights) != 2 || uid <= 0) {
            fprintf(stderr, "usage: %s [-a uid:r|w|rw]... [-u uid]\n", argv[0]);
            return EXIT_FAILURE;
        }
        acl[acl_count].uid = (uid_t)uid;
        acl[acl_count].rights = (strchr(rights, 'r') ? _IO_FLAG_RD : 0u) |
                                (strchr(rights, 'w') ? _IO_FLAG_WR : 0u);
        acl_count++;
    }

    /* Step 2: a channel and a dispatch structure. */
    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    /* Step 2: default handlers for everything, then our own. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    connect_funcs.open = io_open;
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.unblock = io_unblock;
    io_funcs.close_ocb = io_close_ocb;

    /* Step 2: one device, a character special file owned by root, mode 0600. */
    iofunc_attr_init(&bus.attr, S_IFCHR | 0600, NULL, NULL);
    bus.attr.mount = &bus_mount; /* -> our OCB allocator */

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    if (resmgr_attach(dpp, &rattr, "/dev/minican", _FTYPE_ANY, 0, &connect_funcs,
                      &io_funcs, &bus) == -1) {
        perror("resmgr_attach (are you root?)");
        return EXIT_FAILURE;
    }

    if (run_as > 0) {
        drop_root((uid_t)run_as);
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("dispatch_context_alloc");
        return EXIT_FAILURE;
    }
    printf("minican: serving /dev/minican\n");
    fflush(stdout);

    /* Step 2: the message loop. Every open/read/write/close of a client
     * arrives here as a message. */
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
