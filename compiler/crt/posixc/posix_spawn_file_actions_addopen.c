/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawn_file_actions_addopen().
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

        int posix_spawn_file_actions_addopen(

/*  SYNOPSIS */
        posix_spawn_file_actions_t *__restrict actions,
        int fd,
        const char *__restrict path,
        int oflag,
        mode_t mode)

/*  FUNCTION
        Adds opening path with oflag and mode as descriptor fd in the child to
        the list. The path is copied.

    INPUTS
        actions - the list
        fd - the descriptor number the file gets in the child
        path - the file, relative to the child's directory at that point
        oflag, mode - as for open()

    RESULT
        0, or an error number: EBADF for a negative descriptor, ENOMEM.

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
    struct __posix_spawn_action *action;

    if (!actions || !path)
        return EINVAL;
    if (fd < 0)
        return EBADF;
    action = malloc(sizeof(*action) + strlen(path) + 1);
    if (!action)
        return ENOMEM;
    action->kind = __SPAWN_OPEN;
    action->fd = fd;
    action->oflag = oflag;
    action->mode = mode;
    strcpy(action->path, path);
    return append(actions, action);
} /* posix_spawn_file_actions_addopen() */
