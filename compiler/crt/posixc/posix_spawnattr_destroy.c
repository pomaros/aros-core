/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_destroy().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_destroy(

/*  SYNOPSIS */
        posix_spawnattr_t *attr)

/*  FUNCTION
        Destroys spawn attributes. They hold no resources.

    INPUTS
        attr - the attributes

    RESULT
        0, or an error number.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr)
        return EINVAL;
    return 0;
} /* posix_spawnattr_destroy() */
