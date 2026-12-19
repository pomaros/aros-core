/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawn_file_actions_destroy().
*/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawn_file_actions_destroy(

/*  SYNOPSIS */
        posix_spawn_file_actions_t *actions)

/*  FUNCTION
        Frees a list of file actions. It must be initialised again before
        further use.

    INPUTS
        actions - the list to free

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
    struct __posix_spawn_action *action, *next;

    if (!actions)
        return EINVAL;
    for (action = actions->__head; action; action = next)
    {
        next = action->next;
        free(action);
    }
    actions->__head = actions->__tail = NULL;
    return 0;
} /* posix_spawn_file_actions_destroy() */
