/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include <unistd.h>

#include <sys/ioctl.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>

#include <libraries/fd.h>
#include "__fdesc.h"
#include "__tty.h"

/* The requests of a DOS handle: the terminal packets of <dos/tty.h>. Never
   reinterpret handler-private InfoData fields as pointers. */
static int __posixc_tty_ioctl(int fd, fdesc *desc, int request, APTR arg)
{
    struct TTYInfo info;
    SIPTR res2;

    switch (request)
    {
    case TIOCGWINSZ:
    case TIOCSWINSZ:
        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }
        /* struct TTYWinSize is struct winsize */
        return __tty_packet(fd, request == TIOCGWINSZ ? ACTION_TTY_GETWINSIZE
                                                      : ACTION_TTY_SETWINSIZE,
                            (SIPTR)arg, 0, NULL);

    case TIOCSCTTY:
        return __tty_attach(fd, FALSE);

    case TIOCNOTTY:
    {
        struct Process *me = (struct Process *)FindTask(NULL);
        struct FileHandle *fh = __tty_handle(fd);

        if (!fh)
            return -1;
        if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS
            || fh->fh_Type != me->pr_ConsoleTask)
        {
            errno = ENOTTY;
            return -1;
        }
        SetConsoleTask(NULL);
        return 0;
    }

    case TIOCGETD:
        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }
        if (__tty_packet(fd, ACTION_TTY_GETDISC, 0, 0, &res2) != 0)
            return -1;
        *(int *)arg = (int)res2;
        return 0;

    case TIOCSETD:
        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }
        return __tty_packet(fd, ACTION_TTY_SETDISC, *(const int *)arg, 0, NULL);

    case TIOCSIG:
        return __tty_packet(fd, ACTION_TTY_SIGNAL, (int)(IPTR)arg, 0, NULL);

    case FIONREAD:
        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }
        if (__tty_info(fd, &info) != 0)
            return -1;
        *(long *)arg = (info.ti_Flags & TTYF_MASTER) ? info.ti_OutQueue
                                                      : info.ti_InQueue;
        return 0;

    case FIONBIO:
    {
        int flags;

        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }
        if (desc->fcb->privflags & _FCB_ISDIR)
        {
            errno = ENOTTY;
            return -1;
        }
        flags = fcntl(fd, F_GETFL);
        if (flags == -1)
            return -1;
        flags = *(const int *)arg ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
        return fcntl(fd, F_SETFL, flags);
    }
    }

    errno = ENOTTY;
    return -1;
}

/*****************************************************************************

    NAME */

#include <sys/ioctl.h>

        int ioctl(

/*  SYNOPSIS */
        int fd,
        int request,
        ...)

/*  FUNCTION
        Control device. Function to manipulate and fetch special device
        parameters.

    INPUTS
        fd      - file descriptor
        request - ioctl request id, containing request type, input or output
                  type and argument size in bytes. Use macros and defines
                  from <sys/ioctl.h>:

                  TIOCGWINSZ - fill in the struct winsize of a terminal
                  TIOCSWINSZ - set it (on either side of a pseudo-terminal)
                  TIOCSCTTY  - make the terminal the console of the calling
                               process, the calling task the one its break
                               keys reach
                  TIOCNOTTY  - leave the console of the process, when fd is
                               that console
                  TIOCGETD   - get the line discipline (int *): TTYDISC or
                               AMIGADISC
                  TIOCSETD   - set it (const int *), loading its defaults
                  TIOCSIG    - (master side, int by value) raise a signal in
                               the program on the terminal
                  FIONREAD   - bytes a read could return now (long *)
                  FIONBIO    - non-blocking mode on or off (const int *)

        ...     - Other arguments for the specified request

    RESULT
        0, or -1 with errno set: EBADF (invalid descriptor), ENOTTY (no
        terminal, or a request its handler does not implement), EINVAL,
        EFAULT. Foreign hooks define their own return values and errors.

    NOTES
        Terminal requests are the packets of <dos/tty.h>; a pseudo-terminal
        (PTY:) implements all of them. A CON: window implements none and
        returns ENOTTY: its ACTION_DISK_INFO is no geometry contract (CON
        stores a use count in id_InUse, see con_handler.c).
        Foreign descriptor hooks retain their own request handling.

    EXAMPLE
        #include <stdio.h>
        #include <unistd.h>
        #include <sys/ioctl.h>

        {
            int ret;
            struct winsize w;
            ret = ioctl(STDOUT_FILENO, TIOCGWINSZ, &w);
            if(ret)
            {
                printf("ERROR: %d\n", ret);
            }
            else
            {
                printf ("columns: %4d\n", w.ws_col);
                printf ("lines:   %4d\n", w.ws_row);
                printf ("width:   %4d\n", w.ws_xpixel);
                printf ("height:  %4d\n", w.ws_ypixel);
            }
        }

    BUGS

    SEE ALSO
        tcgetattr(), openpty(), <dos/tty.h>

    INTERNALS

******************************************************************************/
{
    fdesc *desc = __getfdesc(fd);
    va_list ap;
    APTR arg;

    /* Every request handled here takes one argument (or none): read it as a
       pointer-sized word. */
    va_start(ap, request);
    arg = va_arg(ap, APTR);
    va_end(ap);

    /* Descriptor owned by another subsystem (e.g. a bsdsocket socket):
       dispatch the ioctl (FIONBIO/FIONREAD/...) through its hook. */
    if (desc == NULL)
    {
        LONG err = 0;
        SIPTR result;

        result = __fdhook(fd, __FDH_IOCTL, (IPTR)(ULONG)request,
                          (IPTR)arg, 0, &err);
        if (result < 0)
            errno = err;
        return result;
    }

    if (!desc->fcb)
    {
        errno = EBADF;
        return -1;
    }
    return __posixc_tty_ioctl(fd, desc, request, arg);
}
