/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2024 function ppoll().
*/

#include <errno.h>

#include "__posixc_poll.h"

/*****************************************************************************

    NAME */
#include <poll.h>

        int ppoll(

/*  SYNOPSIS */
        struct pollfd fds[],
        nfds_t nfds,
        const struct timespec *timeout,
        const sigset_t *sigmask)

/*  FUNCTION
        poll() with a timespec timeout and the signal mask sigmask in
        force during the wait.

    INPUTS
        fds, nfds - as for poll().
        timeout   - NULL waits without limit; rounded up to microseconds.
        sigmask   - NULL keeps the current mask.

    RESULT
        As poll(); EINVAL for a negative or malformed timeout.

    SEE ALSO
        poll(), pselect()

    INTERNALS
        __posixc_poll.c

******************************************************************************/
{
    struct timeval tv;

    if (!timeout)
        return __posixc_wait(fds, nfds, NULL, sigmask);
    if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec > 999999999)
    {
        errno = EINVAL;
        return -1;
    }
    /* past three years a deadline is no deadline (timer.device seconds) */
    if (timeout->tv_sec > 100000000)
        return __posixc_wait(fds, nfds, NULL, sigmask);
    tv.tv_sec = timeout->tv_sec;
    tv.tv_usec = (timeout->tv_nsec + 999) / 1000;
    if (tv.tv_usec == 1000000)
    {
        tv.tv_sec++;
        tv.tv_usec = 0;
    }
    return __posixc_wait(fds, nfds, &tv, sigmask);
} /* ppoll() */
