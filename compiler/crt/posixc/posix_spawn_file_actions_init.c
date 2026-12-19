/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawn_file_actions_init().
*/

#include <errno.h>
#include <string.h>

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawn_file_actions_init(

/*  SYNOPSIS */
        posix_spawn_file_actions_t *actions)

/*  FUNCTION
        Initialises an empty list of file actions for posix_spawn().

    INPUTS
        actions - the list to initialise

    RESULT
        0, or an error number.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawn_file_actions_init(), posix_spawn_file_actions_destroy(),
        posix_spawn_file_actions_addclose(), posix_spawn_file_actions_adddup2(),
        posix_spawn_file_actions_addopen(), posix_spawn_file_actions_addchdir_np(),
        posix_spawn_file_actions_addfchdir_np(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!actions)
        return EINVAL;
    memset(actions, 0, sizeof(*actions));
    return 0;
} /* posix_spawn_file_actions_init() */
