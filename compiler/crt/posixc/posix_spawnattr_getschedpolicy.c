/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getschedpolicy().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getschedpolicy(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        int *__restrict schedpolicy)

/*  FUNCTION
        Returns the scheduling policy (POSIX_SPAWN_SETSCHEDULER) of spawn attributes.

    INPUTS
        attr - the attributes
        schedpolicy - where to store it

    RESULT
        0, or an error number.

    NOTES
        posix_spawn() refuses POSIX_SPAWN_SETSCHEDULER with ENOTSUP.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr || !schedpolicy)
        return EINVAL;
    *schedpolicy = attr->__policy;
    return 0;
} /* posix_spawnattr_getschedpolicy() */
