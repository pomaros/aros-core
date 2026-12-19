/*
    Copyright (C) 1995-2012, The AROS Development Team. All rights reserved.
    
    POSIX.1-2008 function sleep()
*/

/*****************************************************************************

    NAME */
#include <unistd.h>
#include <time.h>

        unsigned int sleep (

/*  SYNOPSIS */
        unsigned int seconds )

/*  FUNCTION
        The sleep() function makes the current process sleep for the
        specified number of seconds or until a signal arrives which
        is not ignored.

    INPUTS
        seconds - The number of seconds to sleep

    RESULT
        Zero if the requested time has elapsed, or the number of seconds
        left to sleep when the process was signaled.

    NOTES
        Built on nanosleep(): a signal handler that runs in the calling
        thread ends the sleep; a signal whose default action ends the
        process ends it during the sleep.

    EXAMPLE
        // Sleep for 10 seconds
        sleep( 10 );
        
    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct timespec req, rem;

    req.tv_sec = seconds;
    req.tv_nsec = 0;
    if (nanosleep(&req, &rem) == 0)
        return 0;
    /* interrupted by a handler: the seconds left, rounded up */
    return (unsigned int)rem.tv_sec + (rem.tv_nsec ? 1 : 0);
} /* sleep */
