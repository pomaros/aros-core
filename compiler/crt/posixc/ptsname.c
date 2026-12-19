/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 ptsname() function
*/

#include <errno.h>

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        char * ptsname(

/*  SYNOPSIS */
        int fd)

/*  FUNCTION
        Returns the name of the slave side of the pseudo-terminal whose
        master side is open on fd.

    INPUTS
        fd - descriptor of a master side

    RESULT
        The name, or NULL with errno set.

    NOTES
        The name is /dev/pts/<unit> in Unix path mode and PTY:<unit>
        otherwise; open() takes either. It stays valid until the next
        ptsname() or ttyname() of the same thread.

    EXAMPLE

    BUGS

    SEE ALSO
        ptsname_r(), posix_openpt(), grantpt(), unlockpt(), openpty()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();

    if (ptsname_r(fd, PosixCBase->tty_name, sizeof(PosixCBase->tty_name)) != 0)
        return NULL;
    return PosixCBase->tty_name;
} /* ptsname() */
