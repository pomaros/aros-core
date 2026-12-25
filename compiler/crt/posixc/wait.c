/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <aros/debug.h>

#include <sys/types.h>
#include <errno.h>

/*****************************************************************************

    NAME */
#include <sys/wait.h>

        pid_t wait(

/*  SYNOPSIS */
        int *status)

/*  FUNCTION
        Waits for child process to change state. State change is one of the
        following events: child has exited, child was terminated by a signal,
        child was stopped by a signal, child was resumed by a signal.
        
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
        
        Parent process will be suspended until a child changes state. If a
        child process has already changed state, function returns immediately.

    INPUTS
        status - Pointer to int where child return status will be stored or
        NULL if you don't want to store status.

    RESULT
        Process id of the child process on success or -1 on error. If an error
        occurred, the global variable errno is set.

    NOTES
        Same as waitpid(-1, status, 0): see waitpid() for which children can
        be waited for and how their status is encoded.

    EXAMPLE

    BUGS

    SEE ALSO
        waitpid()

    INTERNALS

******************************************************************************/
{
    D(bug("wait()\n"));

    return waitpid(-1, status, 0);
}
