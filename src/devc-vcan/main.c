/*
 * devc-vcan - virtual CAN bus driver (resource manager) for QNX 8.0.
 *
 * STEP 1 of 3: the smallest useful resource manager.
 *   Registers /dev/vcan0 in the QNX path space. Whatever a client write()s is
 *   stored in a buffer; a later read() returns it.  No CAN yet - this step is
 *   about the resource-manager framework itself.
 *
 * How a client call reaches this process:
 *
 *   client: write(fd, "hi", 2)
 *      -> libc turns it into an _IO_WRITE message
 *      -> MsgSend() to our channel (the kernel routes it via the path /dev/vcan0)
 *   devc-vcan: dispatch_block() wakes up with the message
 *      -> dispatch_handler() calls our io_write()
 *      -> our return value becomes the client's MsgReply()
 *
 * QNX-specific APIs used:
 *   dispatch_create(), resmgr_attach(), dispatch_block(), dispatch_handler(),
 *   iofunc_func_init(), iofunc_attr_init(), iofunc_read_verify(),
 *   iofunc_write_verify(), resmgr_msgget(), _IO_SET_READ_NBYTES / _IO_SET_WRITE_NBYTES
 *
 * Try it on the target:
 *   devc-vcan &
 *   echo "hello QNX" > /dev/vcan0
 *   cat /dev/vcan0
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
/* ORDER MATTERS: <sys/iofunc.h> must come before <sys/dispatch.h>/<sys/resmgr.h>.
 * It defines RESMGR_OCB_T as `struct _iofunc_ocb`; included later, the handlers'
 * ocb parameter silently becomes `void *` and ocb->offset no longer compiles. */
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>

#include "zgw/zgw.h"

#define VCAN_PATH     "/dev/vcan0"
#define VCAN_BUF_SIZE 256

/* Tables of handler functions.  Filled with QNX defaults, then we override the
 * two operations we care about (read and write). */
static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;

/* Attributes of the device itself: type, permissions, owner, size, times.
 * One attr per device name; every open() of /dev/vcan0 shares it. */
static iofunc_attr_t vcan_attr;

/* Step-1 "device memory": the last data written by any client. */
static char vcan_buf[VCAN_BUF_SIZE];
static size_t vcan_len;

/*
 * read() handler.  Each open() gets its own OCB (open control block) holding a
 * file offset, so two clients reading at the same time don't disturb each other.
 */
static int vcan_io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    /* Standard checks: was the file opened for reading? */
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    /* We don't support special read types (e.g. pread with explicit offset). */
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    size_t offset = (size_t)ocb->offset;
    size_t remaining = offset < vcan_len ? vcan_len - offset : 0;
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > remaining) {
        nbytes = remaining;
    }

    /* Tell the client how many bytes it gets (0 = end of file). */
    _IO_SET_READ_NBYTES(ctp, nbytes);
    if (nbytes == 0) {
        return _RESMGR_NPARTS(0);
    }

    /* Reply with a pointer into our buffer - the kernel copies it straight into
     * the client's memory (no extra copy in our process). */
    SETIOV(ctp->iov, vcan_buf + offset, nbytes);
    ocb->offset += (off_t)nbytes;
    ocb->attr->flags |= IOFUNC_ATTR_ATIME; /* update access time */
    return _RESMGR_NPARTS(1);
}

/* write() handler: replace the buffer with the client's data. */
static int vcan_io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    size_t keep = nbytes < sizeof(vcan_buf) ? nbytes : sizeof(vcan_buf);

    /* The data follows the io_write_t header inside the client's message.
     * resmgr_msgget() copies it out, fetching any part that didn't fit in
     * our receive buffer directly from the client. */
    if (resmgr_msgget(ctp, vcan_buf, keep, sizeof(msg->i)) == -1) {
        return errno;
    }
    vcan_len = keep;
    vcan_attr.nbytes = (off_t)keep; /* what `ls -l /dev/vcan0` shows as size */

    /* Report the full count as written so the client doesn't retry. */
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    return EOK;
}

int main(void)
{
    /* 1. A dispatch structure owns the channel that clients' messages arrive on. */
    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    /* 2. Start from the default handlers, then plug in our own. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS,
                     &io_funcs);
    io_funcs.read = vcan_io_read;
    io_funcs.write = vcan_io_write;

    /* 3. Describe the device: a character device, read/write for everyone. */
    iofunc_attr_init(&vcan_attr, S_IFCHR | 0666, NULL, NULL);

    /* 4. Claim the name in the path space. From now on open("/dev/vcan0")
     *    anywhere in the system is routed to this process. */
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    int id = resmgr_attach(dpp, &rattr, VCAN_PATH, _FTYPE_ANY, 0, &connect_funcs,
                           &io_funcs, &vcan_attr);
    if (id == -1) {
        perror("resmgr_attach (are you root?)");
        return EXIT_FAILURE;
    }

    /* 5. Message loop: block until a client calls us, then dispatch. */
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("dispatch_context_alloc");
        return EXIT_FAILURE;
    }

    printf("devc-vcan %s: serving %s\n", ZGW_VERSION, VCAN_PATH);
    fflush(stdout);

    for (;;) {
        if (dispatch_block(ctp) == NULL) {
            perror("dispatch_block");
            return EXIT_FAILURE;
        }
        dispatch_handler(ctp);
    }
}
