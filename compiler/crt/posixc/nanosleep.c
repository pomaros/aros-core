/*
    Copyright (C) 2008-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function nanosleep().
*/
#include <exec/exec.h>
#include <proto/exec.h>
#include <devices/timer.h>

#include <errno.h>
#include <unistd.h>

#include "__posixc_signal.h"

/*****************************************************************************

    NAME */
#include <time.h>

        int nanosleep (

/*  SYNOPSIS */
        const struct timespec * req, struct timespec *rem)
        
/*  FUNCTION
        Suspends the calling thread for the given time, or until a signal
        handler runs in it.

    INPUTS
        req - time to wait
        rem - NULL, or where the time left is stored when a handler
              interrupted the wait

    RESULT
        0 when the whole time has passed; -1 with errno set otherwise:
        EINTR when a signal handler ran (rem holds the time left), EINVAL
        for an invalid req, EAGAIN when timer.device could not be used.

    NOTES
        The resolution is a microsecond. A signal whose default action ends
        the process ends it during the wait; ignored signals and signals the
        thread blocks do not end the wait. nanosleep() is never restarted
        by SA_RESTART.

    EXAMPLE

    BUGS

    SEE ALSO
        sleep(), usleep(), sigaction()

    INTERNALS

******************************************************************************/
{
    struct timespec left;

    /* Validate the requested interval (POSIX: EINVAL for an out-of-range
       nanosecond count or a NULL request). */
    if (req == NULL || req->tv_sec < 0 ||
        req->tv_nsec < 0 || req->tv_nsec > 999999999)
    {
        errno = EINVAL;
        return -1;
    }

    left = *req;
    for (;;)
    {
        struct MsgPort *port;
        struct timerequest *io = NULL;
        struct timespec start, now;
        BOOL ready = FALSE, done = FALSE;

        port = CreateMsgPort();
        if (port)
            io = (struct timerequest *)CreateIORequest(port, sizeof(*io));
        if (!io || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)io, 0) != 0)
        {
            if (io)
                DeleteIORequest((struct IORequest *)io);
            if (port)
                DeleteMsgPort(port);
            errno = EAGAIN;
            return -1;
        }

        clock_gettime(CLOCK_MONOTONIC, &start);
        io->tr_node.io_Command = TR_ADDREQUEST;
        io->tr_time.tv_secs = left.tv_sec;
        io->tr_time.tv_micro = (left.tv_nsec + 999) / 1000;
        if (io->tr_time.tv_micro >= 1000000)
        {
            io->tr_time.tv_secs++;
            io->tr_time.tv_micro -= 1000000;
        }
        SendIO((struct IORequest *)io);

        while (!done)
        {
            __posixc_sig_wait(1UL << port->mp_SigBit, &ready);
            if (CheckIO((struct IORequest *)io))
                done = TRUE;
            else if (ready)
                break;
        }
        if (!done)
            AbortIO((struct IORequest *)io);
        WaitIO((struct IORequest *)io);
        CloseDevice((struct IORequest *)io);
        DeleteIORequest((struct IORequest *)io);
        DeleteMsgPort(port);

        if (done)
        {
            /* The time is over; a signal that came with it is still
               delivered, the sleep has not been shortened by it. */
            if (ready)
                __posixc_sig_deliver();
            if (rem)
                rem->tv_sec = rem->tv_nsec = 0;
            return 0;
        }

        /* What is left, then the signal: a handler ends the sleep. */
        clock_gettime(CLOCK_MONOTONIC, &now);
        left.tv_sec -= now.tv_sec - start.tv_sec;
        left.tv_nsec -= now.tv_nsec - start.tv_nsec;
        while (left.tv_nsec < 0)
        {
            left.tv_nsec += 1000000000;
            left.tv_sec--;
        }
        while (left.tv_nsec >= 1000000000)
        {
            left.tv_nsec -= 1000000000;
            left.tv_sec++;
        }
        if (left.tv_sec < 0)
            left.tv_sec = left.tv_nsec = 0;

        if (__posixc_sig_deliver() & __POSIXC_SIG_HANDLED)
        {
            if (rem)
                *rem = left;
            errno = EINTR;
            return -1;
        }
        if (left.tv_sec == 0 && left.tv_nsec == 0)
        {
            if (rem)
                rem->tv_sec = rem->tv_nsec = 0;
            return 0;
        }
    }
} /* nanosleep() */
