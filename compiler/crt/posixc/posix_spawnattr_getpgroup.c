/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getpgroup().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getpgroup(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        pid_t *__restrict pgroup)

/*  FUNCTION
        Returns the process group (POSIX_SPAWN_SETPGROUP) of spawn attributes.

    INPUTS
        attr - the attributes
        pgroup - where to store it

    RESULT
        0, or an error number.

    NOTES
        posix_spawn() refuses POSIX_SPAWN_SETPGROUP with ENOTSUP: AROS has no
        process groups.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr || !pgroup)
        return EINVAL;
    *pgroup = attr->__pgroup;
    return 0;
} /* posix_spawnattr_getpgroup() */
