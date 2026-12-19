/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getschedparam().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getschedparam(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        struct sched_param *__restrict schedparam)

/*  FUNCTION
        Returns the scheduling parameters (POSIX_SPAWN_SETSCHEDPARAM) of spawn attributes.

    INPUTS
        attr - the attributes
        schedparam - where to store it

    RESULT
        0, or an error number.

    NOTES
        posix_spawn() refuses POSIX_SPAWN_SETSCHEDPARAM with ENOTSUP.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr || !schedparam)
        return EINVAL;
    *schedparam = attr->__param;
    return 0;
} /* posix_spawnattr_getschedparam() */
