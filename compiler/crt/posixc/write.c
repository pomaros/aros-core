/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER

    POSIX.1-2008 function write().
*/

#include <errno.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <libraries/fd.h>
#include <aros/debug.h>
#include "__fdesc.h"
#include "__dos64.h"
#include "__posixc_poll.h"
#include "__posixc_signal.h"
#include <poll.h>
#include <signal.h>

/*****************************************************************************

    NAME */
#include <unistd.h>

        ssize_t write (

/*  SYNOPSIS */
        int          fd,
        const void * buf,
        size_t       count)

/*  FUNCTION
        Write an amount of characters to the specified file descriptor.

    INPUTS
        fd - The file descriptor to write to
        buf - Write these bytes into the file descriptor
        count - Write that many bytes

    RESULT
        The number of characters written or -1 on error.

    NOTES
        Signals: a call on a full pipe first waits for room where a
        signal can interrupt it. A handler that runs during that wait makes
        the call fail with EINTR, unless its action has SA_RESTART. Signals
        pending when the call starts are delivered first.

    EXAMPLE

    BUGS
        A write larger than the room in a pipe waits for the rest inside
        the pipe handler, where a signal cannot interrupt it.

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    ssize_t cnt;
    int admission_error;
    fcb *file;
    BOOL waited = FALSE;

    /* signals sent while the program did not wait */
    if (__posixc_sig_due())
        __posixc_sig_deliver();

again:
    file = __fcb_hold(fd, &admission_error);
    if (!file)
    {
        if (admission_error)
        {
            errno = admission_error;
            return -1;
        }
        LONG err;
        ssize_t result;
        do
        {
            err = 0;
            result = (ssize_t)__fdhook(fd, __FDH_WRITE, (IPTR)buf, count, 0, &err);
        } while (result < 0 && err == EINTR && __posixc_sig_restart());
        if (result<0) errno=err;
        return result;
    }

    /* A write to a full pipe waits in its handler, where no signal reaches
       it: wait for room here first, holding nothing. */
    if (!waited && __posixc_sig_member() && __fcb_blocks(file))
    {
        int sigflags;

        __fcb_put(file);
        if (__posixc_io_wait(fd, POLLOUT, &sigflags) < 0)
        {
            if (errno == EINTR && !(sigflags & __POSIXC_SIG_NORESTART))
                goto again;
            return -1;
        }
        waited = TRUE;
        goto again;
    }

    cnt = __dos64_write (file, (void *)buf, count);

    if (cnt == -1)
        errno = __stdc_ioerr2errno (IoErr ());

    __fcb_put(file);

    /* A write to a pipe with no reader also sends SIGPIPE to the writing
       thread (POSIX); its default action ends the process, as "git log |
       head" expects. Only in a process of the POSIX runtime. */
    if (cnt == -1 && errno == EPIPE && __posixc_sig_member())
    {
        __posixc_sig_raise(SIGPIPE);
        errno = EPIPE;
    }
    return cnt;
} /* write */

