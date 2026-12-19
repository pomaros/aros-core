/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnattr_getsigdefault().
*/

#include <errno.h>
#include <string.h>

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnattr_getsigdefault(

/*  SYNOPSIS */
        const posix_spawnattr_t *__restrict attr,
        sigset_t *__restrict sigdefault)

/*  FUNCTION
        Returns the set of signals reset to their default action (POSIX_SPAWN_SETSIGDEF) of spawn attributes.

    INPUTS
        attr - the attributes
        sigdefault - where to store it

    RESULT
        0, or an error number.

    NOTES
        A spawned program starts with every signal at its default action on
        AROS: dispositions belong to the program's own C library instance.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_spawnattr_init(), posix_spawnattr_setflags(), posix_spawn()

    INTERNALS

******************************************************************************/
{
    if (!attr || !sigdefault)
        return EINVAL;
    *sigdefault = attr->__sigdefault;
    return 0;
} /* posix_spawnattr_getsigdefault() */
