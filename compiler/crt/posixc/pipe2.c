/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    POSIX.1-2024 function pipe2(); pipe() is pipe2() without flags.
*/

#include <proto/dos.h>
#include <proto/exec.h>
#include <exec/exec.h>

#include <stdio.h>
#include <fcntl.h>
#include <errno.h>

#include "__fdesc.h"
#include "__pipe_name.h"
#include "__posixc_poll.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        int pipe2(

/*  SYNOPSIS */
        int *pipedes,
        int flags)

/*  FUNCTION
        Create a pipe: pipedes[0] reads what pipedes[1] writes.

    INPUTS
        pipedes - receives the two descriptors.
        flags   - O_CLOEXEC: both descriptors close on exec and are not
                  inherited by posix_spawn() children. O_NONBLOCK: reads of
                  an empty pipe and writes to a full one fail with EAGAIN.

    RESULT
        0, or -1 with errno set: EINVAL for other flags, EMFILE, ENOMEM.

    NOTES
        The flags are in place before the descriptors are published in the
        descriptor table, so a posix_spawn() or vfork() in another thread,
        which copies the table under its lock, never inherits a pipe end
        that was meant to be close-on-exec.

    SEE ALSO
        pipe(), fcntl()

    INTERNALS

******************************************************************************/
{
    BPTR reader = BNULL, writer = BNULL;
    int readfd, writefd, error = 0;
    fcb *rfcb = NULL, *wfcb = NULL;
    fdesc *rdesc = NULL, *wdesc = NULL;
    char pipe_name[POSIXC_PIPE_NAME_SIZE];

    if (!pipedes)
    {
        errno = EFAULT;

        return -1;
    }
    if (flags & ~(O_CLOEXEC | O_NONBLOCK))
    {
        errno = EINVAL;
        return -1;
    }

    if (
        (rfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) == NULL ||
        (rdesc = __alloc_fdesc()) == NULL ||
        (wfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) == NULL ||
        (wdesc = __alloc_fdesc()) == NULL
    )
    {
        FreeVec(rfcb);
        if(rdesc)
            __free_fdesc(rdesc);
        FreeVec(wfcb);
        if(wdesc)
            __free_fdesc(wdesc);
        errno = ENOMEM;
        return -1;
    }

    __posixc_pipe_name(pipe_name, (unsigned long)getpid());

    writer = Open(pipe_name, MODE_NEWFILE);
    if (writer)
    {
        reader = Open(pipe_name, MODE_OLDFILE);
        if (!reader)
        {
            error = __stdc_ioerr2errno(IoErr());
            DeleteFile(pipe_name);
            Close(writer);
            writer = BNULL;
        }
    }

    if (!writer)
    {
        if (!error)
            error = __stdc_ioerr2errno(IoErr());
        goto fail;
    }

    InitSemaphore(&rfcb->io_lock);
    InitSemaphore(&wfcb->io_lock);
    rfcb->handle = reader;
    wfcb->handle = writer;

    if ((flags & O_NONBLOCK) &&
        (!__fcb_set_pipe_nonblock(rfcb, TRUE) || !__fcb_set_pipe_nonblock(wfcb, TRUE)))
    {
        error = EIO;
        goto fail;
    }

    /* Each number is picked and reserved in one step: a number picked first
       and claimed later can meanwhile be taken by another thread, and
       claiming an occupied slot closes it. */
    readfd = __getfreefdslot(0);
    writefd = readfd < 0 ? -1 : __getfreefdslot(0);
    if (writefd < 0)
    {
        error = errno;
        if (readfd >= 0)
            __setfdesc(readfd, NULL);
        goto fail;
    }
    rdesc->fdflags = (flags & O_CLOEXEC) ? FD_CLOEXEC : 0;
    rdesc->fcb = rfcb;
    rdesc->fcb->handle    = reader;
    rdesc->fcb->flags     = O_RDONLY | (flags & O_NONBLOCK);
    rdesc->fcb->opencount = 1;

    wdesc->fdflags = rdesc->fdflags;
    wdesc->fcb = wfcb;
    wdesc->fcb->handle    = writer;
    wdesc->fcb->flags     = O_WRONLY | (flags & O_NONBLOCK);
    wdesc->fcb->opencount = 1;

    /* Both ends published in one hold of the table lock, flags already set */
    __fdesc_lock();
    __setfdesc(readfd, rdesc);
    __setfdesc(writefd, wdesc);
    __fdesc_unlock();
    pipedes[0] = readfd;
    pipedes[1] = writefd;
    return 0;

fail:
    if (reader) Close(reader);
    if (writer) Close(writer);
    FreeVec(rfcb);
    FreeVec(wfcb);
    __free_fdesc(rdesc);
    __free_fdesc(wdesc);
    errno = error;
    return -1;
}

