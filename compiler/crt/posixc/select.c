/*
    Copyright (C) 2023, The AROS Development Team. All rights reserved.
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.

    POSIX.1-2008 function select().
*/

#include <errno.h>

#include "__posixc_poll.h"

/*****************************************************************************

    NAME */
#include <sys/select.h>

        int select(

/*  SYNOPSIS */
        int nfds,
        fd_set *restrict readfds,
        fd_set *restrict writefds,
        fd_set *restrict exceptfds,
        struct timeval *restrict timeout)

/*  FUNCTION
        Wait until one of the descriptors below nfds in the sets is ready:
        readable, writable or with urgent data.

    INPUTS
        nfds      - one more than the highest descriptor in the sets.
        readfds, writefds, exceptfds - sets, or NULL; on return they hold
                    the ready descriptors.
        timeout   - NULL waits without limit; zero only looks. It is not
                    changed.

    RESULT
        The number of bits set in the three sets, 0 on timeout, or -1 with
        errno set: EBADF for a descriptor that is not open, EINTR when
        interrupted by a signal, EINVAL.

    NOTES
        The same wait as poll(). A hangup or an error makes a descriptor
        readable, an error makes it writable, as on Linux. Descriptor
        numbers are system-wide on AROS and may pass FD_SETSIZE; sets must
        then be allocated for nfds bits.

    SEE ALSO
        pselect(), poll()

    INTERNALS
        __posixc_poll.c

******************************************************************************/
{
    /* tv_sec is unsigned here (AROS shares the structure with timer.device);
       a POSIX program's negative seconds arrive as a huge count, which must
       be refused, not taken for an endless wait. */
    if (timeout && (timeout->tv_usec < 0 || (int)timeout->tv_sec < 0
                    || timeout->tv_sec > 100000000))
    {
        if (timeout->tv_usec < 0 || (int)timeout->tv_sec < 0)
        {
            errno = EINVAL;
            return -1;
        }
        timeout = NULL;
    }
    return __posixc_select(nfds, readfds, writefds, exceptfds, timeout, NULL);
} /* select() */
