/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Linux function eventfd().
*/

#include <proto/exec.h>
#include <proto/fd.h>
#include <libraries/fd.h>

#include <errno.h>

/*****************************************************************************

    NAME */
#include <sys/eventfd.h>

        int eventfd(

/*  SYNOPSIS */
        unsigned int initval,
        int flags)

/*  FUNCTION
        Create an event counter descriptor, as on Linux: a 64-bit counter
        that read() takes (and resets, or decrements by one with
        EFD_SEMAPHORE) and write() adds to, which poll() and select() see
        readable while it is not zero.

    INPUTS
        initval - initial value of the counter.
        flags   - EFD_CLOEXEC, EFD_NONBLOCK, EFD_SEMAPHORE.

    RESULT
        The descriptor, or -1 with errno set: EINVAL for unknown flags,
        ENOMEM, ENOSYS without fd.library 54.

    NOTES
        read() and write() move exactly 8 bytes (a uint64_t); smaller
        buffers are EINVAL, as is writing 0xffffffffffffffff. A write from
        any task wakes a task waiting in poll(), select() or a blocking
        read() at once. This makes it the waker of event loops (mio, libuv,
        glib).

    SEE ALSO
        eventfd_read(), eventfd_write(), poll(), fd.library/FD_CreateEvent()

    INTERNALS
        The counter lives in fd.library (FD_OWNER_EVENT).

******************************************************************************/
{
    struct Library *FDBase;
    ULONG fdflags = 0;
    LONG fd = -1, error;

    if (flags & ~(EFD_CLOEXEC | EFD_NONBLOCK | EFD_SEMAPHORE))
    {
        errno = EINVAL;
        return -1;
    }
    if (flags & EFD_SEMAPHORE)
        fdflags |= FD_EVENT_SEMAPHORE;
    if (flags & EFD_NONBLOCK)
        fdflags |= FD_EVENT_NONBLOCK;
    if (flags & EFD_CLOEXEC)
        fdflags |= FD_EVENT_CLOEXEC;
    FDBase = OpenLibrary("fd.library", 54);
    if (!FDBase)
    {
        errno = ENOSYS;
        return -1;
    }
    error = FD_CreateEvent(initval, fdflags, &fd);
    CloseLibrary(FDBase);
    if (error)
    {
        errno = error;
        return -1;
    }
    return fd;
} /* eventfd() */
