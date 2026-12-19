/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The signal wait for blocking calls of other libraries.
*/

#include <dos/dos.h>

#include "__posixc_signal.h"

/*****************************************************************************

    NAME */
#include <signal.h>

        int __posixc_signal_deliver(

/*  SYNOPSIS */
        void)

/*  FUNCTION
        Delivers the POSIX signals pending for the calling thread and not
        blocked by its mask: their handlers run here.

    INPUTS

    RESULT
        __POSIXC_SIGNAL_HANDLED when a handler ran, with
        __POSIXC_SIGNAL_NORESTART when one of them had no SA_RESTART: the
        interrupted call then fails with EINTR. 0 when nothing ran.

    NOTES
        Does not return when a signal's default action ends the process, or
        when the process is ending: the calling thread then leaves through
        the program's exit (its task) or the threading library (another
        thread). The caller must hold nothing: no lock, no I/O request, no
        waiter node, no allocated signal bit.

    EXAMPLE

    BUGS

    SEE ALSO
        __posixc_signal_wait(), sigaction()

    INTERNALS

******************************************************************************/
{
    return __posixc_sig_deliver();
}

/*****************************************************************************

    NAME */
#include <signal.h>

        unsigned int __posixc_signal_wait(

/*  SYNOPSIS */
        unsigned int signals,
        int *ready)

/*  FUNCTION
        Waits for one of signals (Exec signals) or for a POSIX signal to
        deliver.

    INPUTS
        signals - the Exec signals the caller waits for
        ready - set to nonzero when __posixc_signal_deliver() has work

    RESULT
        The signals among signals that arrived (they are cleared).

    NOTES
        Returns at once, with *ready set, when a signal is already pending.
        Include __POSIXC_SIGNAL_WAKE in signals to see every break (a
        pthread_cancel()); without it, a break that is no POSIX signal for
        the thread is given back when the wait returns. A thread outside a
        process only waits for signals.

    EXAMPLE

    BUGS

    SEE ALSO
        __posixc_signal_deliver()

    INTERNALS

******************************************************************************/
{
    BOOL r;
    ULONG got = __posixc_sig_wait((ULONG)signals, &r);

    if (ready)
        *ready = r ? 1 : 0;
    return (unsigned int)got;
}
