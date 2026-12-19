/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 tcflush() function
*/

#include <errno.h>

#include "__tty.h"

/*****************************************************************************

    NAME */
#include <termios.h>

        int tcflush(

/*  SYNOPSIS */
        int fd,
        int queue)

/*  FUNCTION
        Discards data written to the terminal open on fd and not yet
        transmitted, or received and not yet read.

    INPUTS
        fd    - descriptor of a terminal
        queue - TCIFLUSH, TCOFLUSH or TCIOFLUSH

    RESULT
        0 on success, -1 with errno set on error.

    NOTES
        Only a pseudo-terminal (PTY:) has queues to discard; anything else
        fails with ENOTTY.

    EXAMPLE

    BUGS

    SEE ALSO
        tcgetattr(), tcsetattr()

    INTERNALS

******************************************************************************/
{
    if (queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH)
    {
        errno = EINVAL;
        return -1;
    }
    return __tty_packet(fd, ACTION_TTY_FLUSH, queue, 0, NULL);
} /* tcflush() */
