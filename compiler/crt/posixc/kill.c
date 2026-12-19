/*
    Copyright (C) 2003-2013, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    POSIX.1-2008 function kill().
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <dos/dos.h>
#include <errno.h>

#include "__posixc_children.h"
#include "__posixc_signal.h"

/*****************************************************************************

    NAME */
#include <signal.h>

        int kill (

/*  SYNOPSIS */
        pid_t pid,
        int   sig)

/*  FUNCTION
        Sends the signal sig to the process pid, or checks that it exists.

    INPUTS
        pid - the process id of the target: the Exec task id of the task
              that runs its program (getpid() in the target)
        sig - a signal number from 1 to 64, or 0 to check that the process
              exists

    RESULT
        0 when the process exists and, for a nonzero sig, was sent it;
        -1 with errno set otherwise: ESRCH when there is no such process,
        EINVAL for a signal number out of range, ENOSYS for a pid of 0 or
        less.

    NOTES
        A program that uses posixc.library is a process: the signal is
        delivered in one of its threads that does not block it, when that
        thread gets to a delivery point. Every blocking call of posixc and
        pthread is one (read(), write(), poll(), select(), waitpid(), the
        sleeps, sigsuspend(), the condition, join, mutex and semaphore
        waits), and so are the entry of read() and write(). A handler set
        with sigaction() or signal() runs there; the default action of
        SIGTERM, SIGKILL, SIGINT, SIGHUP, SIGQUIT and most other signals
        ends the whole process: its exit runs (without atexit functions),
        its threads stop, its descriptors are closed, and waitpid() in its
        parent reports WIFSIGNALED with WTERMSIG(status) == sig. SIGKILL
        cannot be caught, ignored or blocked. A thread that never reaches a
        delivery point (a loop that calls no C library function) takes the
        signal when it next does.

        A task that is not such a process, a plain AmigaDOS command for
        instance, is sent SIGBREAKF_CTRL_C, the AROS break signal, for
        every signal whose default action ends a process; whether it stops
        is up to its code. Signals that are ignored by default (SIGCHLD,
        SIGURG, SIGWINCH, SIGCONT) and the stop signals are not sent to it.

        A signal sent to the calling process is delivered before kill()
        returns when the calling thread does not block it.

        A spawned child that has exited but was not waited for still
        exists: kill() returns 0 for it and sends nothing.

        Process groups (pid 0 or below) are not supported.

    EXAMPLE

    BUGS

    SEE ALSO
        sigaction(), sigprocmask(), posix_spawn(), waitpid(), raise()

    INTERNALS
        Processes are found by pid in posixc.library's list of them
        (__posixc_signal.c). A child of posix_spawn() is otherwise looked
        up under the lock of the program's children list, which its exit
        takes too; any other Task is looked up and signalled under
        Forbid(), as C:Break does.

******************************************************************************/
{
    struct Task *task;
    BOOL breaks;
    int error;

    if (sig < 0 || sig > _SIGMAX)
    {
        errno = EINVAL;
        return -1;
    }

    if (pid <= 0)
    {
        /* No process groups */
        errno = ENOSYS;
        return -1;
    }

    error = __posixc_sig_kill(pid, sig);
    if (error != ESRCH)
    {
        if (error)
        {
            errno = error;
            return -1;
        }
        return 0;
    }

    /* Not a process of this library: an exited child not yet waited for,
       or a plain task, which knows the break signal only. */
    if (__posixc_children_signal(pid, 0))
        return 0;

    switch (sig)
    {
    case 0:
    case SIGCHLD:
    case SIGURG:
    case SIGCONT:
    case SIGWINCH:
    case SIGSTOP:
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU:
        breaks = FALSE;
        break;
    default:
        breaks = TRUE;
        break;
    }

    Forbid();
    task = FindTaskByPID((ULONG)pid);
    if (task && breaks)
        Signal(task, SIGBREAKF_CTRL_C);
    Permit();

    if (!task)
    {
        errno = ESRCH;
        return -1;
    }
    return 0;
} /* kill() */
