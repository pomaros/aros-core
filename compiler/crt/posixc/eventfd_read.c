/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    glibc function eventfd_read().
*/

#include <unistd.h>

/*****************************************************************************

    NAME */
#include <sys/eventfd.h>

        int eventfd_read(

/*  SYNOPSIS */
        int fd,
        eventfd_t *value)

/*  FUNCTION
        Read an event counter.

    RESULT
        0, or -1 with errno set by read().

    SEE ALSO
        eventfd(), eventfd_write()

******************************************************************************/
{
    return read(fd, value, sizeof(*value)) == sizeof(*value) ? 0 : -1;
} /* eventfd_read() */
