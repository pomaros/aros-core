/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2024 ptsname_r() function
*/

#include <errno.h>
#include <string.h>

#include "__cwd_runtime.h"
#include "__tty.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int ptsname_r(

/*  SYNOPSIS */
        int fd,
        char *buf,
        size_t len)

/*  FUNCTION
        Stores in buf the name of the slave side of the pseudo-terminal
        whose master side is open on fd.

    INPUTS
        fd  - descriptor of a master side
        buf - where the name goes
        len - size of buf

    RESULT
        0, or an error number (errno is set to it too): EBADF, ENOTTY when
        fd is no master, ERANGE when len is too small.

    NOTES
        The name is /dev/pts/<unit> in Unix path mode and PTY:<unit>
        otherwise; open() takes either.

    EXAMPLE

    BUGS

    SEE ALSO
        ptsname(), posix_openpt(), openpty()

    INTERNALS

******************************************************************************/
{
    struct TTYInfo info;
    char name[__TTY_NAME_MAX];

    if (__tty_info(fd, &info) != 0)
        return errno;
    if (!(info.ti_Flags & TTYF_MASTER))
        return errno = ENOTTY;
    __tty_slave_name(name, info.ti_Unit, __cwd_runtime_conversion());
    if (!buf || strlen(name) >= len)
        return errno = ERANGE;
    strcpy(buf, name);
    return 0;
} /* ptsname_r() */
