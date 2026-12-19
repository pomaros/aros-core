/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnp().
*/

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnp(

/*  SYNOPSIS */
        pid_t *__restrict pid,
        const char *__restrict file,
        const posix_spawn_file_actions_t *file_actions,
        const posix_spawnattr_t *__restrict attrp,
        char *const argv[__restrict],
        char *const envp[__restrict])

/*  FUNCTION
        As posix_spawn(), but a file without a directory part is searched for
        in the directories of the caller's PATH.

    INPUTS
        pid - where the child's process id is stored, or NULL
        file - the program, searched in PATH when it has no directory part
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

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawn()

    INTERNALS

******************************************************************************/
{
    return __posix_spawn(pid, file, 1, file_actions, attrp, argv, envp);
} /* posix_spawnp() */
