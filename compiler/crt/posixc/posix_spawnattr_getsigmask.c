/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getsigmask().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getsigmask(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        sigset_t *__restrict sigmask)

/*  FUNCTION
        Returns the signal mask of the child (POSIX_SPAWN_SETSIGMASK) of spawn attributes.

    INPUTS
        attr - the attributes
        sigmask - where to store it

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
    if (!attr || !sigmask)
        return EINVAL;
    *sigmask = attr->__sigmask;
    return 0;
} /* posix_spawnattr_getsigmask() */
