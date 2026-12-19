/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    BSD login_tty() function
*/

#include <errno.h>
#include <unistd.h>

#include "__tty.h"

/*****************************************************************************

    NAME */
#include <pty.h>

        int login_tty(

/*  SYNOPSIS */
        int fd)

/*  FUNCTION
        Makes the terminal open on fd the controlling terminal and the
        standard input, output and error of the caller.

    INPUTS
        fd - descriptor of a terminal

    RESULT
        0 on success, -1 with errno set on error.

    NOTES
        AROS has no fork(): this acts on the calling process. Its console
        (pr_ConsoleTask, what Open("*") and /dev/tty reach) becomes the
        terminal and the calling task gets its break keys; then fd is
        duplicated onto 0, 1 and 2 and closed. A program spawned with
        posix_spawn() gets the same with POSIX_SPAWN_SETSID and the
        terminal on its descriptor 0.

    EXAMPLE

    BUGS

    SEE ALSO
        posix_openpt(), grantpt(), unlockpt(), ptsname(), openpty()

    INTERNALS

******************************************************************************/
{
    if (__tty_attach(fd, FALSE) != 0)
        return -1;
    if (dup2(fd, STDIN_FILENO) == -1 || dup2(fd, STDOUT_FILENO) == -1
        || dup2(fd, STDERR_FILENO) == -1)
        return -1;
    if (fd > STDERR_FILENO)
        close(fd);
    return 0;
} /* login_tty() */
