/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawn().
*/

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawn(

/*  SYNOPSIS */
        pid_t *__restrict pid,
        const char *__restrict path,
        const posix_spawn_file_actions_t *file_actions,
        const posix_spawnattr_t *__restrict attrp,
        char *const argv[__restrict],
        char *const envp[__restrict])

/*  FUNCTION
        Starts the program path as a new process, with the arguments argv and
        the environment envp, and stores its process id in *pid. The child gets
        a copy of the caller's descriptors (descriptors marked FD_CLOEXEC are
        closed before the program runs), its current directory, umask,
        credentials and signal mask. The file actions are then applied in order
        in the child, followed by the attributes.

        posix_spawn() returns once the program has been found and accepted and
        the file actions are done. Every failure up to that point, including a
        missing or non-executable program, is its return value; no child is left
        behind then. The program is loaded after that, in the child, so the
        caller does not wait for a large one. If loading fails (a damaged file,
        no memory for it) the child writes the reason to its standard error and
        exits with status 127.

    INPUTS
        pid - where the child's process id is stored, or NULL
        path - the program
        file_actions - descriptor and directory changes for the child, or NULL
        attrp - spawn attributes, or NULL
        argv - the arguments, argv[0] being the program name, NULL terminated
        envp - the environment, NULL terminated; NULL keeps the caller's

    RESULT
        0 on success, else an error number (errno is not changed): EINVAL,
        ENOENT, EACCES, ENOEXEC, ENOMEM, EBADF and others from the file actions,
        ENOTSUP for an attribute flag that cannot be honoured, EAGAIN when no
        process can be created, ENOSYS when the caller is not a DOS Process.

    NOTES
        Any thread of a program may spawn, several at the same time. The child
        is waited for with waitpid() from any thread of the program; its exit
        status has WIFEXITED() true and WEXITSTATUS() equal to the low eight bits
        of the program's return code.

        Honoured flags: POSIX_SPAWN_RESETIDS, POSIX_SPAWN_SETSIGMASK,
        POSIX_SPAWN_SETSIGDEF (a new program starts with every signal at its
        default action) and POSIX_SPAWN_SETSID: after the file actions, the
        terminal on the child's descriptor 0 becomes its console
        (pr_ConsoleTask: Open("*"), CONSOLE:, /dev/tty) and the child the
        task its break keys reach, which is what setsid() followed by
        ioctl(0, TIOCSCTTY) does in a forked child; with no terminal on
        descriptor 0 the child has no console. POSIX_SPAWN_SETPGROUP,
        POSIX_SPAWN_SETSCHEDPARAM and POSIX_SPAWN_SETSCHEDULER fail with
        ENOTSUP: AROS has no process groups and no scheduling policy for a
        process.

        The program's file is held open until it is loaded: deleting it right
        after posix_spawn() can fail with EBUSY.

        The program gets the larger of the caller's stack, the caller's CLI
        stack and 1 MB.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnp(), posix_spawn_file_actions_init(), posix_spawnattr_init(),
        waitpid(), kill()

    INTERNALS

******************************************************************************/
{
    return __posix_spawn(pid, path, 0, file_actions, attrp, argv, envp);
} /* posix_spawn() */
