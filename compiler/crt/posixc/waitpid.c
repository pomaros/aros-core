/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <exec/lists.h>
#include <exec/tasks.h>

#include <errno.h>
#include <sys/wait.h>

#include "__posixc_children.h"
#include "__posixc_signal.h"

/* After a wait that received these signals: TRUE (errno EINTR) when a
   signal handler without SA_RESTART ran; any other signal was delivered
   and the wait goes on. Nothing is held here. */
static BOOL interrupted(ULONG received)
{
    if (!(received & __POSIXC_SIGWAKE) || !__posixc_sig_ready(received))
        return FALSE;
    if (__posixc_sig_deliver() & __POSIXC_SIG_NORESTART)
    {
        errno = EINTR;
        return TRUE;
    }
    return FALSE;
}

static pid_t wait_child(pid_t pid, int *status, int options)
{
    struct ETask *et;
    ULONG tid = pid;
    pid_t ret = -1;
    ULONG child_status;
    BOOL running;

    D(bug("waitpid(%d, %p, %d)\n", pid, status, options));

    et = GetETask(FindTask(NULL));
    if(!et)
    {
        /* only ETasks are fertile */
        errno = ECHILD;
        return -1;
    }
    
    if (pid < -1 || pid == 0)
    {
        /* process groups not yet supported */
        errno = EINVAL;
        return -1;
    }

    if (pid == -1)
        tid = 0;

    if (options & ~WNOHANG)
    {
        /* option not yet supported */
        errno = EINVAL;
        return -1;
    }

    /* Spawned children first, from any thread of the program. A wildcard
       wait that has running spawned children also takes an Exec child that
       exits first; SIGF_CHILD then ends the wait as well. */
    for (;;)
    {
        ULONG also = __POSIXC_SIGWAKE;

        ret = __posixc_children_wait(pid, status, NULL, FALSE, &running);
        if (ret > 0)
            return ret;
        if (!running)
            break;
        if (pid == -1)
        {
            SetSignal(0, SIGF_CHILD);
            child_status = ChildStatus(0);
            if (child_status == CHILD_EXITED)
                break;
            if (child_status == CHILD_ACTIVE)
                also |= SIGF_CHILD;
        }
        if (options & WNOHANG)
            return 0;
        ret = __posixc_children_wait(pid, status, &also, TRUE, &running);
        if (ret > 0)
            return ret;
        if (interrupted(also))
            return -1;
    }
    ret = -1;

    /* Exec snapshots both active and exited children under their native
       locks. Do not inspect its message list from the C runtime. Clearing
       SIGF_CHILD before each look keeps an exit between the look and the
       Wait() from being missed. */
    for (;;)
    {
        SetSignal(0, SIGF_CHILD);
        child_status = ChildStatus(tid);
        if (child_status == CHILD_NOTFOUND || child_status == CHILD_NOTNEW)
        {
            errno = ECHILD;
            return -1;
        }
        if (child_status == CHILD_EXITED)
            break;
        if (options & WNOHANG)
            return 0;
        D(bug("waitpid: wait for %d to die\n", tid));
        if (interrupted(Wait(SIGF_CHILD | __POSIXC_SIGWAKE)))
            return -1;
    }

    et = (struct ETask *)ChildWait(tid);
    if (et != (struct ETask *)CHILD_NOTNEW)
    {
        if (status && !__posixc_sig_exitstatus(et, status, FALSE))
            *status = __posixc_exit_status(et->et_Result1);
        ret = et->et_UniqueID;
        ChildFree(et->et_UniqueID);
    }
    else
        errno = ECHILD;
    
    D(bug("waitpid: leaving (%d)\n", ret));

    return ret;
}

/*****************************************************************************

    NAME */
#include <sys/wait.h>

        pid_t waitpid(

/*  SYNOPSIS */
        pid_t pid,
        int *status,
        int options)

/*  FUNCTION
        Waits for child process with given process id to change state. State
        change is one of the following events: child has exited, child was
        terminated by a signal, child was stopped by a signal, child was
        resumed by a signal.
        
        The function stores status of the process that changed state in the
        pointer given as status argument.

        The following macros can be used to extract information from the
        status value:

        WIFEXITED(status)    - true if the process has exited
        WEXITSTATUS(status)  - exit status of the exited process
        WIFSIGNALED(status)  - true if the child process was terminated by a
                               signal
        WTERMSIG(status)     - number of the signal that caused process
                               termination
        WIFSTOPPED(status)   - true if the child process was stopped by a
                               signal
        WSTOPSIG(status)     - number of the signal that caused child process
                               stop
        WIFCONTINUED(status) - true if the child process was resumed by the
                               SIGCONT signal.

        Unless WNOHANG option is set, parent process will be suspended until a
        child changes state. If a child process has already changed state,
        function returns immediately.

    INPUTS
        pid - Process id of the process you want to wait for or -1 to wait for
                any child process
        status - Pointer to int where child status will be stored or NULL if
                you don't want to store status.
        options - ORed zero or more of the following constants:
        
            WNOHANG - return immediately if no child process changed state

    RESULT
        Process id of the child process on success or -1 on error. If an error
        occurred, the global variable errno is set.

    NOTES
        A child started with posix_spawn() can be waited for by any thread of
        the program that started it. A child of vfork() can only be waited
        for by the Task that called vfork(); this also holds for any Exec
        child created with NP_NotifyOnDeath set to TRUE.

        The status of a child that exited has WIFEXITED() true and
        WEXITSTATUS() equal to the low eight bits of its return code
        (RETURN_WARN, RETURN_ERROR and RETURN_FAIL are 5, 10 and 20). A
        child a signal ended (kill(), its default action) has WIFSIGNALED()
        true and WTERMSIG() equal to the signal.

        A signal handler that runs during the wait makes it fail with EINTR,
        unless its action has SA_RESTART: the wait then goes on.

    EXAMPLE

    BUGS

    SEE ALSO
        wait(), kill()

    INTERNALS
        No process is ever stopped or continued: WIFSTOPPED and WIFCONTINUED
        are false, and WUNTRACED and WCONTINUED are not supported.

        The et_UniqueID field of the ETask structure is used as process id.
        Spawned children are kept in a list shared by the program's threads
        (__posixc_children.c); vfork() children are Exec children. A child
        ended by a signal leaves its status in its ETask
        (__posixc_signal.c).

******************************************************************************/
{
    pid_t ret = wait_child(pid, status, options);

    /* a break the wait took that was no POSIX signal stays for its user */
    __posixc_sig_settle();
    return ret;
}
