/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getflags().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getflags(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        short *__restrict flags)

/*  FUNCTION
        Returns the flags of spawn attributes.

    INPUTS
        attr - the attributes
        flags - where to store the flags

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
    if (!attr || !flags)
        return EINVAL;
    *flags = attr->__flags;
    return 0;
} /* posix_spawnattr_getflags() */
