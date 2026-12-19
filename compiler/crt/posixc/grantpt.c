/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 grantpt() function
*/

#include <errno.h>

#include "__tty.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int grantpt(

/*  SYNOPSIS */
        int fd)

/*  FUNCTION
        Gives the caller access to the slave side of the pseudo-terminal
        whose master side is open on fd.

    INPUTS
        fd - descriptor of a master side

    RESULT
        0 on success, -1 with errno set on error.

    NOTES
        A pseudo-terminal's slave belongs to whoever opens it and is
        usable as soon as the master exists: the call only checks that fd
        is a master.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_openpt(), grantpt(), unlockpt(), ptsname(), openpty()

    INTERNALS

******************************************************************************/
{
    struct TTYInfo info;

    if (__tty_info(fd, &info) != 0)
    {
        if (errno == ENOTTY)
            errno = EINVAL;
        return -1;
    }
    if (!(info.ti_Flags & TTYF_MASTER))
    {
        errno = EINVAL;
        return -1;
    }
    return 0;
} /* grantpt() */
