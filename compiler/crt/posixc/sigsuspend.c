/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function sigsuspend().
*/

#include "__posixc_intbase.h"

#include <proto/exec.h>
#include <dos/dos.h>

#include <string.h>
#include <errno.h>

/*****************************************************************************

    NAME */

#include <signal.h>

        int sigsuspend (

/*  SYNOPSIS */
        const sigset_t *mask)

/*  FUNCTION
        Replace the callers signal mask temporarily, and suspend the
        process until a signal is delivered that either terminates it
        or invokes a signal handler.

    INPUTS
        mask - the temporary signal mask to use while suspended

    RESULT
        Always returns -1 with errno set to EINTR (successful return
        after a signal handler) or EFAULT (bad pointer).

    NOTES
        Returns once a handler has run in the calling thread. A signal
        whose default action ends the process ends it here; ignored
        signals do not end the wait. A CTRL-C typed in the program's Shell
        is SIGINT.

    EXAMPLE

    BUGS

    SEE ALSO
        sigprocmask(), sigaction(), pause()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    sigset_t oldmask;

    if (!mask)
    {
        errno = EFAULT;
        return -1;
    }

    if (!PosixCBase)
    {
        errno = EINVAL;
        return -1;
    }

    /* The temporary mask is in place for the wait and for the handlers. */
    oldmask = PosixCBase->sigmask;
    PosixCBase->sigmask = *mask;

    if (!PosixCBase->sigthread.proc)
        /* Not part of a process: only a break can end the wait. */
        Wait(SIGBREAKF_CTRL_C);
    else
    {
        for (;;)
        {
            BOOL ready = __posixc_sig_ready(0);

            if (!ready)
                __posixc_sig_wait(0, &ready);
            if (ready && (__posixc_sig_deliver() & __POSIXC_SIG_HANDLED))
                break;
        }
    }

    PosixCBase->sigmask = oldmask;

    /* sigsuspend always returns -1 with EINTR */
    errno = EINTR;
    return -1;

} /* sigsuspend */
