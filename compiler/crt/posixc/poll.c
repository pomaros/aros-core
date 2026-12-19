/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2008 function poll().
*/

#include "__posixc_poll.h"

/*****************************************************************************

    NAME */
#include <poll.h>

        int poll(

/*  SYNOPSIS */
        struct pollfd fds[],
        nfds_t nfds,
        int timeout)

/*  FUNCTION
        Wait until one of the descriptors is ready for the events asked.

    INPUTS
        fds     - nfds entries: fd (negative: ignored), events, and revents,
                  which receives the result.
        nfds    - number of entries; zero makes a plain timed sleep.
        timeout - milliseconds; -1 waits without limit, 0 only looks.

    RESULT
        The number of entries whose revents is not zero, 0 on timeout, or
        -1 with errno set: EINTR when interrupted by a signal, EINVAL,
        ENOMEM, ENOSYS without fd.library.

    NOTES
        Every kind of descriptor may be mixed in one call: files, pipes,
        consoles, sockets of either kind, eventfd() counters. POLLERR,
        POLLHUP and POLLNVAL are reported whether asked or not. Files are
        always ready. The wait sleeps until a descriptor changes; it does
        not poll. A descriptor closed by another thread during the wait is
        still watched as it was until the call returns.

    SEE ALSO
        ppoll(), select(), eventfd(), fd.library/FD_Poll()

    INTERNALS
        __posixc_poll.c

******************************************************************************/
{
    struct timeval tv;

    if (timeout < 0)
        return __posixc_wait(fds, nfds, NULL, NULL);
    tv.tv_sec = timeout / 1000;
    tv.tv_usec = (timeout % 1000) * 1000;
    return __posixc_wait(fds, nfds, &tv, NULL);
} /* poll() */
