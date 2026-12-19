/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 posix_openpt() function
*/

#include <errno.h>
#include <fcntl.h>

#include "__fdesc.h"
#include "__cwd_runtime.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int posix_openpt(

/*  SYNOPSIS */
        int oflag)

/*  FUNCTION
        Opens the master side of a new pseudo-terminal.

    INPUTS
        oflag - O_RDWR, optionally with O_NOCTTY

    RESULT
        A descriptor of the master side, or -1 with errno set.

    NOTES
        The master is a DOS handle on PTY: (L:pty-handler, see <dos/tty.h>);
        /dev/ptmx is the same in Unix path mode. O_NOCTTY is implied: AROS
        has no controlling terminal that an open could take.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_openpt(), grantpt(), unlockpt(), ptsname(), openpty()

    INTERNALS

******************************************************************************/
{
    if ((oflag & O_ACCMODE) != O_RDWR || (oflag & ~(O_ACCMODE | O_NOCTTY | O_CLOEXEC)))
    {
        errno = EINVAL;
        return -1;
    }
    return __open(__FD_FIRSTFREE, __cwd_runtime_conversion() ? "/dev/ptmx" : "PTY:",
                  O_RDWR | (oflag & O_CLOEXEC), 0);
} /* posix_openpt() */
