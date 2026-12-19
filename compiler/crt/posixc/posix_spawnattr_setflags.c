/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_setflags().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_setflags(

/*  SYNOPSIS */
        posix_spawnattr_t *attr,
        short flags)

/*  FUNCTION
        Sets the flags of spawn attributes: POSIX_SPAWN_RESETIDS,
        POSIX_SPAWN_SETPGROUP, POSIX_SPAWN_SETSIGDEF, POSIX_SPAWN_SETSIGMASK,
        POSIX_SPAWN_SETSCHEDPARAM, POSIX_SPAWN_SETSCHEDULER, POSIX_SPAWN_SETSID.

    INPUTS
        attr - the attributes
        flags - the flags, ORed

    RESULT
        0, or EINVAL for an unknown flag.

    NOTES
        posix_spawn() honours RESETIDS, SETSIGDEF, SETSIGMASK and SETSID (the
        terminal on the child's descriptor 0 becomes its console). It fails
        with ENOTSUP when SETPGROUP, SETSCHEDPARAM or SETSCHEDULER is set:
        AROS has no process groups and no scheduling policy for a process.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr || (flags & ~__SPAWN_KNOWN))
        return EINVAL;
    attr->__flags = flags;
    return 0;
} /* posix_spawnattr_setflags() */
