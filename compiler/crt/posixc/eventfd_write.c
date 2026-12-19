/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    glibc function eventfd_write().
*/

#include <unistd.h>

/*****************************************************************************

    NAME */
#include <sys/eventfd.h>

        int eventfd_write(

/*  SYNOPSIS */
        int fd,
        eventfd_t value)

/*  FUNCTION
        Add to an event counter.

    RESULT
        0, or -1 with errno set by write().

    SEE ALSO
        eventfd(), eventfd_read()

******************************************************************************/
{
    return write(fd, &value, sizeof(value)) == sizeof(value) ? 0 : -1;
} /* eventfd_write() */
