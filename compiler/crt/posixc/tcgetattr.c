/*
    Copyright (C) 2016, The AROS Development Team. All rights reserved.
*/

#include <proto/dos.h>
#include <unistd.h>

#include "__fdesc.h"
#include "__tty.h"

/*****************************************************************************

    NAME */

#include <sys/ioctl.h>
#include <termios.h>
#include <errno.h>

    int tcgetattr(

/*  SYNOPSIS */
        int fd,
        struct termios *t)

/*  FUNCTION
        Get terminal attributes.

    INPUTS
        fd      - file descriptor
        t       - struct termios where attributes are put

    RESULT
         0      - success
        -1      - error

    NOTES
        A pseudo-terminal (PTY:) reports its full state. Another interactive
        handle (a CON: window) reports the defaults of a console, with
        ICANON and ECHO cleared once tcsetattr() made it raw.

    EXAMPLE

    BUGS

    SEE ALSO
        ioctl()

    INTERNALS

******************************************************************************/
{
    fdesc *fdesc = __getfdesc(fd);
    int saved = errno;
    int i;

    if (!fdesc || !fdesc->fcb)
    {
        errno = EBADF;
        return -1;
    }

    if (!t)
    {
        errno = EFAULT;
        return -1;
    }
    /* Directory descriptors contain a FileLock, not a DOS FileHandle. */
    if ((fdesc->fcb->privflags & (_FCB_ISDIR | _FCB_PIDFD)) ||
        !IsInteractive(fdesc->fcb->handle))
    {
        errno = ENOTTY;
        return -1;
    }

    /* struct TTYModes is the start of struct termios */
    if (__tty_packet(fd, ACTION_TTY_GETATTR, (SIPTR)t, 0, NULL) == 0)
        return 0;
    if (errno != ENOTTY)
        return -1;

    /* A console without terminal packets */
    t->c_iflag = ICRNL;
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = CS8 | CREAD;
    t->c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN;
    for (i = 0; i < NCCS; i++)
        t->c_cc[i] = _POSIX_VDISABLE;
    t->c_cc[VEOF] = 0x1c;
    t->c_cc[VINTR] = 0x03;
    t->c_cc[VERASE] = 0x08;
    t->c_cc[VKILL] = 0x18;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
    if (fdesc->fcb->privflags & _FCB_CONSOLERAW)
        t->c_lflag &= ~(ICANON | ECHO | ECHOE | ECHOK);
    errno = saved;
    return 0;
}
