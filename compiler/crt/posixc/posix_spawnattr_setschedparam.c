/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_setschedparam().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_setschedparam(

/*  SYNOPSIS */
        posix_spawnattr_t *__restrict attr,
        const struct sched_param *__restrict schedparam)

/*  FUNCTION
        Sets the scheduling parameters (POSIX_SPAWN_SETSCHEDPARAM) of spawn attributes.

    INPUTS
        attr - the attributes
        schedparam - the new value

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
    attr->__param = *schedparam;
    return 0;
} /* posix_spawnattr_setschedparam() */
