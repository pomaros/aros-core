/*
    Copyright (C) 2008-2013, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function ttyname().
*/

#include <proto/exec.h>
#include <dos/dosextens.h>
#include <errno.h>

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"
#include "__tty.h"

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
        or ptsname() of the same thread.

    EXAMPLE

    BUGS

    SEE ALSO
        isatty(), ptsname()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();
    char *name = PosixCBase->tty_name;
    int unix_paths = __cwd_runtime_conversion();
    struct FileHandle *fh = __tty_handle(fd);
    struct TTYInfo info;
    const char *fixed;
    int i;

    if (!fh)
        return NULL;
    if (__tty_info(fd, &info) == 0)
    {
        if (!(info.ti_Flags & TTYF_MASTER))
        {
            __tty_slave_name(name, info.ti_Unit, unix_paths);
            return name;
        }
        fixed = unix_paths ? "/dev/ptmx" : "PTY:";
    }
    else
    {
        struct Process *me = (struct Process *)FindTask(NULL);

        if (errno != ENOTTY)
            return NULL;
        if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS
            || !IsInteractive(MKBADDR(fh)) || fh->fh_Type != me->pr_ConsoleTask)
        {
            errno = ENOTTY;
            return NULL;
        }
        fixed = unix_paths ? "/dev/tty" : "CONSOLE:";
    }
    for (i = 0; fixed[i]; i++)
        name[i] = fixed[i];
    name[i] = 0;
    return name;
} /* ttyname() */
