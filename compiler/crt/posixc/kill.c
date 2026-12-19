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

/*****************************************************************************

    NAME */
#include <signal.h>

        int kill (

/*  SYNOPSIS */
        pid_t pid,
        int   sig)

/*  FUNCTION
        Asks the process pid to terminate, or checks that it exists.

    INPUTS
        pid - the process id of the target (its Exec task id)
        sig - 0 to check that the process exists; SIGHUP, SIGINT, SIGQUIT,
              SIGTERM or SIGKILL to ask it to terminate

    RESULT
        0 when the process exists and, for a nonzero sig, was signalled;
        -1 with errno set otherwise: ESRCH when there is no such process,
        EINVAL for any other signal, ENOSYS for a pid of 0 or less.

    NOTES
        AROS has no way to destroy a running task safely: its memory,
        libraries and handles belong to it, not to a process record the
        system could reclaim. kill() therefore sends SIGBREAKF_CTRL_C, the
        AROS break signal, for every terminating signal, SIGKILL included.
        Whether the target stops is up to its code: AROS programs check
        for the break, a POSIX program sees it as SIGINT in sigsuspend().
        A program that never looks at the break keeps running; SIGKILL
        then cannot be made to work as POSIX says.

        A spawned child that has exited but was not waited for still
        exists: kill() returns 0 for it and sends nothing.

        Process groups (pid 0 or below) and other signals (SIGSTOP,
        SIGCONT, SIGUSR1, ...) are not supported.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawn(), waitpid(), sigsuspend()

    INTERNALS
        A child of posix_spawn() is signalled under the lock of the
        program's children list, which its exit takes too, so the Task
        cannot go away meanwhile. Any other Task is looked up and signalled
        under Forbid(), as C:Break does.

******************************************************************************/
{
    ULONG signals;
    struct Task *task;

    switch (sig)
    {
    case 0:
        signals = 0;
        break;

    case SIGHUP:
    case SIGINT:
    case SIGQUIT:
    case SIGTERM:
    case SIGKILL:
        signals = SIGBREAKF_CTRL_C;
        break;

    default:
        errno = EINVAL;
        return -1;
    }

    if (pid <= 0)
    {
        /* No process groups */
        errno = ENOSYS;
        return -1;
    }

    if (__posixc_children_signal(pid, signals))
        return 0;

    Forbid();
    task = FindTaskByPID((ULONG)pid);
    if (task && signals)
        Signal(task, signals);
    Permit();

    if (!task)
    {
        errno = ESRCH;
        return -1;
    }
    return 0;
} /* kill() */
