/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function sigpending().
*/

#include <string.h>
#include <errno.h>

/*****************************************************************************

    NAME */

#include <signal.h>

#include "__posixc_intbase.h"

        int sigpending (

/*  SYNOPSIS */
        sigset_t *set)

/*  FUNCTION
        Return the set of signals that are pending for delivery.

    INPUTS
        set - receives the set of pending signals

    RESULT
        0 on success, -1 on error with errno set.

    NOTES
        The set holds the signals sent to the process or to the calling
        thread that the calling thread blocks.

    EXAMPLE

    BUGS

    SEE ALSO
        sigprocmask(), sigaction()

    INTERNALS

******************************************************************************/
{
    if (!set)
    {
        errno = EFAULT;
        return -1;
    }

    return __posixc_sig_pending(set);

} /* sigpending */
