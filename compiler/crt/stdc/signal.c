/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.
*/

#include <errno.h>
#include <string.h>

#include "__signal.h"
#include "__sigprovider.h"

/*****************************************************************************

    NAME */

#include <signal.h>

        __sighandler_t *signal(

/*  SYNOPSIS */
        int signum,
        __sighandler_t *handler)

/*  FUNCTION
        Set signal handler for a signal.

    INPUTS
        signum - the signal number to register a handler for
        handler - the signal handler; can be SIG_IGN, SIG_DFL or a function
                  pointer that will handle the signal

    RESULT
        The old handler that was replaced by the new handler.

    NOTES
        In a program that uses posixc.library the action is the one of the
        whole process, shared by its threads, and also applies to signals
        other programs send it with kill(). SIGKILL and SIGSTOP cannot be
        given a handler or ignored there (SIG_ERR, errno EINVAL).

    EXAMPLE

    BUGS

    SEE ALSO
        sigaction()

    INTERNALS
        When signal() is used, SA_SIGINFO mode and sa_mask are cleared
        so that the handler is treated as a plain signal(2)-style handler.

******************************************************************************/
{
    const struct CRTSignalProvider *provider;
    APTR process = __stdc_sigprocess(&provider);
    struct signal_func_data *sigfuncdata;

    /* A process of the POSIX runtime has one action per signal for all
       its threads, which kill() from another program also uses. */
    if (process)
    {
        __sighandler_t *old = SIG_ERR;
        int error = provider->sp_Signal(process, signum, handler, &old);

        if (error)
        {
            errno = error;
            return SIG_ERR;
        }
        return old;
    }

    sigfuncdata = __stdc_sig_getfuncdata(signum);
    if (!sigfuncdata)
        return SIG_ERR;

    __sighandler_t *ret = sigfuncdata->sigfunc;
    sigfuncdata->sigfunc = handler;
    sigfuncdata->sigaction_func = NULL;
    sigfuncdata->sa_flags = 0;
    memset(&sigfuncdata->sa_mask, 0, sizeof(sigset_t));

    return ret;
}
