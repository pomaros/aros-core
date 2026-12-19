/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2008 ttyname_r() function
*/

#include <proto/exec.h>
#include <dos/dosextens.h>
#include <errno.h>
#include <string.h>

#include "__cwd_runtime.h"
#include "__tty.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        int ttyname_r(

/*  SYNOPSIS */
        int fd,
        char *buf,
        size_t len)

/*  FUNCTION
        Stores in buf the name of the terminal open on fd.

    INPUTS
        fd  - a descriptor
        buf - where the name goes
        len - size of buf

    RESULT
        0, or an error number (errno is set to it too): EBADF, ENOTTY when
        fd is no terminal or one without a name, ERANGE when len is too
        small.

    NOTES
        A pseudo-terminal's slave is /dev/pts/<unit> (PTY:<unit> without Unix
        paths) and its master /dev/ptmx (PTY:). Another interactive handle
        has a name only when it is the console of the calling process:
        /dev/tty (CONSOLE:).

    EXAMPLE

    BUGS

    SEE ALSO
        ttyname(), isatty(), ptsname_r()

    INTERNALS

******************************************************************************/
{
    int unix_paths = __cwd_runtime_conversion();
    struct FileHandle *fh = __tty_handle(fd);
    struct TTYInfo info;
    char name[__TTY_NAME_MAX];

    if (!fh)
        return errno;
    if (__tty_info(fd, &info) == 0)
    {
        if (!(info.ti_Flags & TTYF_MASTER))
            __tty_slave_name(name, info.ti_Unit, unix_paths);
        else
            strcpy(name, unix_paths ? "/dev/ptmx" : "PTY:");
    }
    else
    {
        struct Process *me = (struct Process *)FindTask(NULL);

        if (errno != ENOTTY)
            return errno;
        if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS
            || !IsInteractive(MKBADDR(fh)) || fh->fh_Type != me->pr_ConsoleTask)
            return errno = ENOTTY;
        strcpy(name, unix_paths ? "/dev/tty" : "CONSOLE:");
    }
    if (!buf || strlen(name) >= len)
        return errno = ERANGE;
    strcpy(buf, name);
    return 0;
} /* ttyname_r() */
