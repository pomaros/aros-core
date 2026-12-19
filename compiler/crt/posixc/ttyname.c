/*
    Copyright (C) 2008-2013, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function ttyname().
*/

#include <errno.h>

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        char * ttyname(

/*  SYNOPSIS */
        int fd)
        
/*  FUNCTION
        Returns the name of the terminal open on fd.

    INPUTS
        fd - a descriptor

    RESULT
        The name, or NULL with errno set: EBADF, or ENOTTY when fd is no
        terminal or one without a name.

    NOTES
        A pseudo-terminal's slave is /dev/pts/<unit> (PTY:<unit> without Unix
        paths) and its master /dev/ptmx (PTY:). Another interactive handle
        has a name only when it is the console of the calling process:
        /dev/tty (CONSOLE:). The name stays valid until the next ttyname()
        or ptsname() of the same thread; ttyname_r() fills a buffer.

    EXAMPLE

    BUGS

    SEE ALSO
        ttyname_r(), isatty(), ptsname()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();

    if (ttyname_r(fd, PosixCBase->tty_name, sizeof(PosixCBase->tty_name)) != 0)
        return NULL;
    return PosixCBase->tty_name;
} /* ttyname() */
