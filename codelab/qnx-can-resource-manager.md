id: qnx-can-resource-manager
title: Build a Virtual CAN Bus Driver on QNX 8.0: Resource Manager, Blocking Reads and Access Control
summary: Write a small QNX resource manager that serves /dev/minican. Clients use plain echo and cat to send and receive CAN frames, reads block without polling, and the driver decides per caller uid who may read or write, then drops root.
categories: Automotive, Getting Started
tags: intermediate
platforms: QEMU
published: 2026-12-12
featured: false
status: draft
authors: Abbos Madaliyev
feedback_link: https://github.com/qnx/codelabs/issues

# Build a Virtual CAN Bus Driver on QNX 8.0

## Overview
Duration: 3:00

On QNX, a device driver is just a process. It claims a name in the path space, such
as `/dev/minican`. From then on, every `open()`, `read()`, `write()` and `close()` a
client makes on that name reaches the driver as a **message**. This kind of process is
called a **resource manager**, and it is the most QNX thing you can write.

In this codelab you build `minican`, a virtual CAN bus in about 300 lines of C:

```text
 sender                         minican (resource manager)                 reader
 echo 123#DEAD > /dev/minican   ─ _IO_WRITE ─►  ring of frames  ◄─ _IO_READ ─  cat /dev/minican
                                               wakes every parked reader ──► reply
```

### What you'll learn

- How `resmgr_attach()` puts a name in the QNX path space, and how the `iofunc` layer
  fills in default behaviour for you.
- How to give **every `open()` its own state** with a custom OCB.
- How to make `read()` **block without a thread or a poll loop**: the driver simply does
  not reply yet (`_RESMGR_NOREPLY`), and answers later with `MsgReply()`.
- How to handle Ctrl-C on a blocked reader (`io_unblock`).
- How to decide **who** may read or write, using the caller's credentials
  (`ConnectClientInfo()`), and how to **drop root** with `procmgr_ability()`.

### What you'll need

- QNX SDP 8.0 on a Linux or WSL2 host, with the `qcc` toolchain.
  A free non-commercial license is enough.
- A QNX 8.0 target. This codelab uses an x86_64 QEMU image made with `mkqnximage`,
  with SSH access as root. Any QNX 8.0 target works; only the `qcc -V` variant changes.
- Basic C. No previous QNX experience is needed.

The full source is one file:
[`minican.c`](https://github.com/Abbosbek00107/qnx-zonal-gateway/blob/main/codelab/minican/minican.c).
It is a teaching-sized version of `devc-vcan`, the CAN driver of the
[QNX Zonal Gateway](https://github.com/Abbosbek00107/qnx-zonal-gateway) project.

## Set up the toolchain and the target
Duration: 10:00

Load the SDP environment in every host terminal you build in:

```bash
source ~/qnx800/qnxsdp-env.sh
qcc -V 2>&1 | head -3        # lists the compiler variants
```

If you don't have a target yet, create a QEMU image and start it:

```bash
mkdir -p ~/qnx-vm && cd ~/qnx-vm
mkqnximage --type=qemu --arch=x86_64 --ssh-ident=$HOME/.ssh/id_ed25519.pub
mkqnximage --run
```

Note the IP address the target prints when it boots. The examples below use
`192.168.122.59`; replace it with yours:

```bash
export TARGET=192.168.122.59
ssh root@$TARGET uname -a     # QNX localhost 8.0.0 ...
```

Get the code and build it:

```bash
curl -LO https://raw.githubusercontent.com/Abbosbek00107/qnx-zonal-gateway/main/codelab/minican/minican.c
qcc -Vgcc_ntox86_64 -Wall -o minican minican.c
scp minican root@$TARGET:/tmp/
```

Positive
: For an AArch64 target such as a Raspberry Pi 5, build with `-Vgcc_ntoaarch64le` instead.

The next steps walk through the file part by part, with an experiment after each one.

## Claim a name in the path space
Duration: 8:00

A resource manager needs three things: a **channel** to receive messages, a **table of
handlers**, and a **name**. This is the end of `main()`:

```c
dispatch_t *dpp = dispatch_create();                 /* channel + dispatch layer */

iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                 _RESMGR_IO_NFUNCS, &io_funcs);      /* POSIX defaults for everything */
connect_funcs.open = io_open;                        /* ...then override what we need */
io_funcs.read      = io_read;
io_funcs.write     = io_write;
io_funcs.unblock   = io_unblock;
io_funcs.close_ocb = io_close_ocb;

iofunc_attr_init(&bus.attr, S_IFCHR | 0600, NULL, NULL);  /* a char device, root, 0600 */

resmgr_attach(dpp, &rattr, "/dev/minican", _FTYPE_ANY, 0,
              &connect_funcs, &io_funcs, &bus);      /* claim the name */

dispatch_context_t *ctp = dispatch_context_alloc(dpp);
for (;;) {
    dispatch_block(ctp);     /* wait for the next message from any client */
    dispatch_handler(ctp);   /* call the matching handler */
}
```

`iofunc_func_init()` is the reason resource managers stay small: `stat()`, `lseek()`,
`chmod()`, `fstat()` and the rest already work. You only write the handlers whose
behaviour is special.

Start the driver on the target and look at what appeared:

```bash
ssh root@$TARGET
cd /tmp && ./minican &
ls -l /dev/minican
```

```text
minican: serving /dev/minican
crw-------  1 root root 0,   1 2026-12-12 11:14 /dev/minican
```

`/dev/minican` is not a file on any disk. The process manager simply routes every
request for that name to the `minican` process.

## One OCB per open(): nodes on a bus
Duration: 6:00

On a CAN bus every node sees every frame, and each node reads at its own pace. So each
`open()` needs its own read position. In QNX, per-open state lives in the **OCB** (open
control block), and per-device state lives in the **attribute** structure. You extend
both by putting the standard structure first:

```c
struct bus;
struct node;
#define IOFUNC_ATTR_T struct bus       /* BEFORE including <sys/iofunc.h> */
#define IOFUNC_OCB_T  struct node
#include <sys/iofunc.h>
#include <sys/dispatch.h>

struct bus {
    iofunc_attr_t attr;               /* MUST be first */
    char ring[RING][FRAME_MAX];       /* the last 64 frames */
    unsigned long long head;          /* sequence number of the next frame */
    struct node *nodes;               /* every open file descriptor */
};

struct node {
    iofunc_ocb_t hdr;                 /* MUST be first */
    struct node *next;
    unsigned long long seq;           /* next frame this node will read */
    int waiting_rcvid;                /* client parked in read(), or -1 */
    size_t waiting_max;
};
```

The `iofunc` layer allocates OCBs through the mount structure, so you can hook in your
own allocator:

```c
static iofunc_funcs_t node_funcs = {
    .nfuncs = 2, .ocb_calloc = node_calloc, .ocb_free = node_free,
};
static iofunc_mount_t bus_mount = {.funcs = &node_funcs};
...
bus.attr.mount = &bus_mount;
```

`node_calloc()` starts a new node at `bus.head`, so it only sees frames sent after it
opened, as on a real bus, and adds the node to `bus.nodes`. `node_free()` removes it.

Positive
: The server is single-threaded: one `dispatch_block()` loop handles every client one
message at a time. So the bus needs no mutex. Add a thread pool later, and you add
locking with it.

## write(): put a frame on the bus
Duration: 6:00

A client's `write()` arrives as an `_IO_WRITE` message. The header says how many bytes
follow; `resmgr_msgget()` copies them out of the client's buffer:

```c
static int io_write(resmgr_context_t *ctp, io_write_t *msg, struct node *n)
{
    int status = iofunc_write_verify(ctp, msg, &n->hdr, NULL); /* opened for write? */
    if (status != EOK) return status;

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char text[FRAME_MAX];
    if (nbytes == 0 || nbytes > FRAME_MAX - 2) return EINVAL;
    if (resmgr_msgget(ctp, text, nbytes, sizeof(msg->i)) != (ssize_t)nbytes)
        return EFAULT;
    /* ...strip '\n', check "123#DEADBEEF" syntax, store in the ring... */

    _IO_SET_WRITE_NBYTES(ctp, nbytes);   /* write() returns nbytes */
    return EOK;                          /* the iofunc layer replies for us */
}
```

Returning an `errno` value such as `EINVAL` makes the client's `write()` fail with that
error. Try it:

```bash
echo 123#DEADBEEF > /dev/minican && echo ok
echo hello > /dev/minican; echo "rc=$?"
```

```text
ok
rc=1
```

## read() that blocks: deferred replies
Duration: 10:00

This is the heart of the codelab. When a client calls `read()`, it sends a message and
waits, **REPLY-blocked in the kernel**, until the server replies. Usually the server
replies at once. But nothing forces it to:

```c
static int io_read(resmgr_context_t *ctp, io_read_t *msg, struct node *n)
{
    ...
    size_t len = collect(n, buf, max);          /* unread frames for this node */
    if (len > 0) {
        MsgReply(ctp->rcvid, (long)len, buf, len);
        return _RESMGR_NOREPLY;                 /* we replied ourselves */
    }
    if (n->hdr.ioflag & O_NONBLOCK)
        return EAGAIN;
    n->waiting_rcvid = ctp->rcvid;              /* remember who is waiting... */
    n->waiting_max = max;
    return _RESMGR_NOREPLY;                     /* ...and do NOT reply */
}
```

`_RESMGR_NOREPLY` tells the dispatch layer "don't answer this one". The client stays
blocked and uses no CPU. The server goes straight back to `dispatch_block()` and
serves other clients. When a frame arrives, `io_write()` answers every parked reader:

```c
for (struct node *r = bus.nodes; r != NULL; r = r->next) {
    if (r->waiting_rcvid != -1) {
        size_t len = collect(r, buf, r->waiting_max);
        if (len > 0) {
            MsgReply(r->waiting_rcvid, (long)len, buf, len);
            r->waiting_rcvid = -1;
        }
    }
}
```

There are no reader threads, no condition variables and no polling. The `rcvid` *is*
the waiting client.

Try it with two shells on the target:

```bash
# shell 1
cat /dev/minican
```

```bash
# shell 2
pidin -p cat
echo 123#DEADBEEF > /dev/minican
echo 7FF#0102 > /dev/minican
```

```text
     pid tid name                 prio STATE          Blocked
12103710   1 proc/boot/cat         10r REPLY          12091417
```

`cat` is REPLY-blocked on the `minican` process, and shell 1 prints the frames the
moment they are written:

```text
123#DEADBEEF
7FF#0102
```

### Ctrl-C on a blocked reader

If the parked client gets a signal, the kernel cannot just wake it: the client is
waiting for *our* reply. So the kernel sends the server an **unblock pulse** instead,
and we release the client with `EINTR`:

```c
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
```

Press Ctrl-C in shell 1: `cat` exits immediately. Without `io_unblock` it would hang
until the next frame. `io_close_ocb()` does the same with `EBADF` when a client dies.
If `minican` itself dies, every blocked reader gets an error instead of hanging
(`cat: /dev/minican: No such process`). That comes from the kernel, for free.

## Who is calling? Access control in open()
Duration: 8:00

The device is mode `0600 root`, so normally only root can open it. We want finer rules,
for example "uid 1000 may listen, uid 1001 may also send". A resource manager can ask
the kernel who the client is, and the answer can't be forged:

```c
static int io_open(resmgr_context_t *ctp, io_open_t *msg, struct bus *b, void *extra)
{
    struct _client_info info;
    if (ConnectClientInfo(ctp->info.scoid, &info, 0) == -1)
        return errno;
    uid_t uid = info.cred.euid;
    unsigned want = msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR);
    unsigned have = (uid == 0) ? (_IO_FLAG_RD | _IO_FLAG_WR) : rights_from_acl(uid);
    if (want & ~have) {
        fprintf(stderr, "minican: DENIED open(...) by pid %d uid %d\n", info.pid, uid);
        return EACCES;
    }
    iofunc_attr_lock(&b->attr);
    int status = iofunc_ocb_attach(ctp, msg, NULL, &b->attr, NULL);  /* create the OCB */
    iofunc_attr_unlock(&b->attr);
    return status;
}
```

`connect.ioflag` holds the access mode: `O_RDONLY` arrives as `_IO_FLAG_RD`, `O_WRONLY`
as `_IO_FLAG_WR`, and `O_RDWR` as both. Because we attach the OCB ourselves, the policy
replaces the mode-bit check instead of adding to it.

The rules come from the command line: `-a uid:r|w|rw`. Restart the driver with a policy
and test it with `on -u`, which runs a command under another uid:

```bash
slay minican
./minican -a 1000:r -a 1001:rw &
on -u 1000:1000 sh -c "echo 1#00 > /dev/minican"      # 1000 may only read
on -u 1001:1001 sh -c "echo 200#BB > /dev/minican" && echo sent
on -u 1003:1003 cat /dev/minican                      # not in the policy
```

```text
sh: cannot create /dev/minican: Permission denied
sent
cat: /dev/minican: Permission denied
```

The driver logs every refusal, so the policy is also an audit trail:

```text
minican: DENIED open(w) by pid 11874335 uid 1000
minican: DENIED open(r) by pid 11935776 uid 1003
```

## Leave root
Duration: 6:00

`minican` needs root for exactly one thing: `resmgr_attach()` claims a name in the path
space. After that, root is only a risk. A bug in `io_write()` should not give an
attacker the whole system. QNX lets a process give up individual **abilities**, and
**lock** them so they can never come back:

```c
static void drop_root(uid_t uid)
{
    const unsigned gone = PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT |
                          PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK;
    if (procmgr_ability(0,
            gone | PROCMGR_AID_PATHSPACE, gone | PROCMGR_AID_SPAWN,
            gone | PROCMGR_AID_FORK,      gone | PROCMGR_AID_IO,
            gone | PROCMGR_AID_INTERRUPT, gone | PROCMGR_AID_MEM_PHYS,
            gone | PROCMGR_AID_REBOOT,    gone | PROCMGR_AID_CLOCKSET,
            PROCMGR_AID_EOL) != EOK ||
        setgroups(0, NULL) != 0 ||            /* root's extra groups too */
        setgid(uid) != 0 || setuid(uid) != 0) {
        perror("minican: drop root");
        exit(EXIT_FAILURE);
    }
    if (setuid(0) == 0) {                     /* there must be no way back */
        fprintf(stderr, "minican: still able to become root, refusing to run\n");
        exit(EXIT_FAILURE);
    }
}
```

Denying in **both** domains (`ROOT` and `NONROOT`) means that even a way back to uid 0
would not bring the abilities back. Call it right after `resmgr_attach()`. The name
stays attached, and clients keep working.

```bash
slay minican
./minican -a 1000:r -a 1001:rw -u 1002 &
pidin -F "%a %U %N" | grep minican
```

```text
minican: running as uid 1002, root abilities denied and locked
minican: serving /dev/minican
11784217       1002 minican
```

Negative
: Two QNX 8.0 details worth knowing. First, asking `procmgr_ability()` to re-allow a
**locked** ability returns `EOK` but changes nothing. So test the *effect* (for
example, `setuid(0)` must fail), not the return code. Second, `MsgSend()` to another
user's server needs no ability, but `MsgSendPulse()` to another user's process needs
`PROCMGR_AID_CONNECTION`. Keep it if your service sends heartbeat pulses to a
supervisor.

## Where to go next
Duration: 2:00

You built a real QNX driver: a name in the path space, per-open state, reads that block
in the kernel instead of in a loop, signal-safe unblocking, kernel-verified access
control and a process that gives up root.

`devc-vcan` in the [QNX Zonal Gateway](https://github.com/Abbosbek00107/qnx-zonal-gateway)
extends the same design:

- **Binary frames and several buses**: one process serves `/dev/vcan0..2`, one
  attribute structure per bus.
- **A thread pool**: multiple threads in the `dispatch_block()` loop, plus a mutex
  around the bus.
- **`devctl()`** for statistics (`io_funcs.devctl`, `__DIOF`).
- **A network ingress thread** that injects frames from the host at its own
  `SCHED_FIFO` priority.
- **A per-bus policy file** (`config/vcan.acl`), so the Android head-unit bridge can't
  even open the safety bus.

### Further reading

- QNX documentation: *Writing a Resource Manager* (resmgr and iofunc libraries)
- `procmgr_ability()` in the QNX C Library Reference
- `ConnectClientInfo()`, `MsgReply()`, `MsgError()` in the QNX C Library Reference
