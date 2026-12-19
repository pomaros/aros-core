/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function sigaction().
*/

#include <aros/debug.h>
#include <string.h>
#include <errno.h>

/* Access stdc internals for signal_func_data */
#include "__posixc_signal.h"

/*****************************************************************************

    NAME */
#include <signal.h>

        int sigaction (

/*  SYNOPSIS */
        int signum,
        const  struct  sigaction  *act,
        struct sigaction *oldact)

/*  FUNCTION
        Examine and change a signal action.

    INPUTS
        signum - signal number to examine/change (must not be SIGKILL or
                 SIGSTOP)
        act    - if non-NULL, set the signal action to this value
        oldact - if non-NULL, store the previous signal action here

    RESULT
        0 on success, -1 on error with errno set.

    NOTES
        The action belongs to the process: all its threads share it, and
        it applies to signals sent by raise(), by kill() from this or any
        other program, and to a CTRL-C typed in the program's Shell
        (SIGINT). Handlers run at delivery points (see kill()), in a thread
        that does not block the signal, with sa_mask and the signal itself
        (unless SA_NODEFER) added to that thread's mask.

        Supported sa_flags: SA_SIGINFO (si_signo, si_code SI_USER, si_pid of
        the sender; no machine context), SA_RESETHAND, SA_NODEFER and
        SA_RESTART (read(), write() and waitpid() restart after the handler
        instead of failing with EINTR). SA_ONSTACK, SA_NOCLDSTOP and
        SA_NOCLDWAIT are accepted and have no effect. Setting SIG_IGN
        discards the signal where it is pending. SIGKILL and SIGSTOP cannot
        be changed (EINVAL).

    EXAMPLE

    BUGS

    SEE ALSO
        signal(), sigprocmask(), raise()

    INTERNALS
        Uses the shared signal_func_data array in StdCIntBase so that
        signal() and sigaction() stay synchronized.

******************************************************************************/
{
    int error = __posixc_sig_action(signum, act, oldact);

    if (error)
    {
        errno = error;
        return -1;
    }
    return 0;

} /* sigaction */
