/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    GNU/BSD extension posix_spawn_file_actions_addfchdir_np().
*/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "__spawn.h"

static int append(posix_spawn_file_actions_t *actions,
    struct __posix_spawn_action *action)
{
    action->next = NULL;
    if (actions->__tail)
        actions->__tail->next = action;
    else
        actions->__head = action;
    actions->__tail = action;
    return 0;
}

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawn_file_actions_addfchdir_np(

/*  SYNOPSIS */
        posix_spawn_file_actions_t *actions,
        int fd)

/*  FUNCTION
        Adds changing the child's current directory to the directory open as
        fd in the child to the list.

    INPUTS
        actions - the list
        fd - a descriptor of a directory in the child

    RESULT
        0, or an error number: EBADF for a negative descriptor, ENOMEM.

    NOTES
        An extension of glibc, musl and the BSDs, standardised by POSIX.1-2024
        as posix_spawn_file_actions_addfchdir().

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
    struct __posix_spawn_action *action;

    if (!actions)
        return EINVAL;
    if (fd < 0)
        return EBADF;
    action = malloc(sizeof(*action));
    if (!action)
        return ENOMEM;
    action->kind = __SPAWN_FCHDIR;
    action->fd = fd;
    return append(actions, action);
} /* posix_spawn_file_actions_addfchdir_np() */
