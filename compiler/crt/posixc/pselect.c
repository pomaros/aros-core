/*
    Copyright (C) 2023, The AROS Development Team. All rights reserved.
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.

    POSIX.1-2008 function pselect().
*/

#include <errno.h>

#include "__posixc_poll.h"

/*****************************************************************************

    NAME */
#include <sys/select.h>

        int pselect(

/*  SYNOPSIS */
        int nfds,
        fd_set *restrict readfds,
        fd_set *restrict writefds,
        fd_set *restrict exceptfds,
        const struct timespec *restrict timeout,
        const sigset_t *restrict sigmask)

/*  FUNCTION
        select() with a timespec timeout and the signal mask sigmask in
        force during the wait.

    INPUTS
        As select(); timeout is rounded up to microseconds; sigmask NULL
        keeps the current mask.

    RESULT
        As select().

    SEE ALSO
        select(), ppoll()

    INTERNALS
        __posixc_poll.c

******************************************************************************/
{
    struct timeval tv;

    if (!timeout || timeout->tv_sec > 100000000)
        return __posixc_select(nfds, readfds, writefds, exceptfds, NULL, sigmask);
    if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec > 999999999)
    {
        errno = EINVAL;
        return -1;
    }
    tv.tv_sec = timeout->tv_sec;
    tv.tv_usec = (timeout->tv_nsec + 999) / 1000;
    if (tv.tv_usec == 1000000)
    {
        tv.tv_sec++;
        tv.tv_usec = 0;
    }
    return __posixc_select(nfds, readfds, writefds, exceptfds, &tv, sigmask);
} /* pselect() */
