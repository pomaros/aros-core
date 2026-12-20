/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#ifndef POSIXC_MMAN_PLATFORM_H
#define POSIXC_MMAN_PLATFORM_H
#include <aros/kernel.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/dos.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "__fd_namespace.h"
#include "__fdesc.h"
#include "__dos64.h"

static KRN_PageProtect page_operation(void)
{
    APTR KernelBase = OpenResource("kernel.resource");
    intptr_t op = KernelBase ? KrnGetSystemAttr(KATTR_PageProtect) : -1;
    return op == -1 ? NULL : (KRN_PageProtect)op;
}

static void *reserve_pages(size_t size)
{
    APTR KernelBase = OpenResource("kernel.resource");
    return KrnAllocPages(NULL, size, MEMF_PUBLIC | MEMF_RESERVE);
}

static void release_pages(void *address, size_t size)
{
    APTR KernelBase = OpenResource("kernel.resource");
    KrnFreePages(address, size);
}

/* Pin the description across every short read. Neither the namespace
 * table lock nor the map lock may be held during a DOS operation. */
static int snapshot(int fd, void *data, size_t length, int64_t offset)
{
    int error = 0;
    fcb *file = __holdfcb(fd, &error);
    QUAD size, pending, old = -1;

    if (!file) return error ? error : EBADF;
    __fcb_lock(file);
    pending = file->seekpastend;
    if ((file->flags & O_ACCMODE) == O_WRONLY) {
        error = EACCES;
        goto out;
    }
    if (!file->handle || (file->privflags & (_FCB_ISDIR | _FCB_PIDFD))) {
        error = ENODEV;
        goto out;
    }
    if (file->privflags & _FCB_FLUSHONREAD) {
        file->privflags &= ~_FCB_FLUSHONREAD;
        Flush(file->handle);
    }
    size = __dos64_getsize(file);
    if (size < 0) {
        error = ENODEV;
        goto out;
    }
    /* The kernel cleared the pages, including the tail beyond EOF. */
    while (length && offset < size) {
        size_t n = length > 1024 * 1024 ? 1024 * 1024 : length;
        QUAD got;
        if (size - offset < (QUAD)n) n = size - offset;
        if (old < 0) {
            got = __dos64_transfer_at(file, data, n, offset, FALSE);
            if (got == -2) {
                /* Restore the physical cursor separately from a deferred
                 * seek beyond EOF, which DOS itself may reject. */
                file->seekpastend = 0;
                old = __dos64_getpos(file);
                if (old < 0 || __dos64_seek(file, offset, OFFSET_BEGINNING) < 0) {
                    error = __stdc_ioerr2errno(IoErr());
                    break;
                }
            }
        }
        if (old >= 0) got = __dos64_read(file, data, n);
        if (got < 0) {
            error = __stdc_ioerr2errno(IoErr());
            break;
        }
        if (!got) break;
        data = (char *)data + got;
        offset += got;
        length -= got;
    }
    if (old >= 0 && __dos64_seek(file, old, OFFSET_BEGINNING) < 0 && !error)
        error = __stdc_ioerr2errno(IoErr());
out:
    file->seekpastend = pending;
    __fcb_unlock(file);
    __releasefcb(file);
    return error;
}
#endif
