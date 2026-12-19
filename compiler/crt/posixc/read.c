/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER

    POSIX.1-2008 function read().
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

/*****************************************************************************

    NAME */
#include <unistd.h>

        ssize_t read (

/*  SYNOPSIS */
        int    fd,
        void * buf,
        size_t count)

/*  FUNCTION
        Read an amount of bytes from a file descriptor.

    INPUTS
        fd - The file descriptor to read from
        buf - The buffer to read the bytes into
        count - Read this many bytes.

    RESULT
        The number of characters read (may range from 0 when the file
        descriptor contains no more characters to count) or -1 on error.

    NOTES
        Signals: a call on an empty pipe or a console with no input first waits for data where a
        signal can interrupt it. A handler that runs during that wait makes
        the call fail with EINTR, unless its action has SA_RESTART. Signals
        pending when the call starts are delivered first.

    EXAMPLE

    BUGS

    SEE ALSO
        open(), read(), fread()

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
    file = __holdfcb(fd, &admission_error);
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
            result = (ssize_t)__fdhook(fd, __FDH_READ, (IPTR)buf, count, 0, &err);
        } while (result < 0 && err == EINTR && __posixc_sig_restart());
        if (result<0) errno=err;
        return result;
    }

    __fcb_lock(file);
    BOOL directory = (file->privflags & _FCB_ISDIR) != 0;
    __fcb_unlock(file);
    if (directory)
    {
        errno = EISDIR;
        __releasefcb(file);
        return -1;
    }

    /* A pipe or console read waits in its handler, where no signal reaches
       it: wait for data here first, holding nothing. */
    if (!waited && __posixc_sig_member() && __fcb_blocks(file))
    {
        int sigflags;

        __releasefcb(file);
        if (__posixc_io_wait(fd, POLLIN, &sigflags) < 0)
        {
            if (errno == EINTR && !(sigflags & __POSIXC_SIG_NORESTART))
                goto again;
            return -1;
        }
        waited = TRUE;
        goto again;
    }

    cnt = __dos64_read (file, buf, count);

    if (cnt == -1)
        errno = __stdc_ioerr2errno (IoErr ());

    __releasefcb(file);
    return cnt;
} /* read */

