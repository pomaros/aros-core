/*
    Copyright (C) 1995-2013, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function getpid().
*/

#include <proto/exec.h>
#include <assert.h>

#include "__vfork.h"
#include "__posixc_intbase.h"

/*****************************************************************************

    NAME */
#include <sys/types.h>
#include <unistd.h>

        pid_t getpid (

/*  SYNOPSIS */
        )

/*  FUNCTION
        Returns the process ID of the calling process

    RESULT
        The process ID of the calling process.

    NOTES
        The id is the Exec task id (et_UniqueID) of the task that runs the
        program; its pthread workers answer the same id.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    struct ETask *et;

    if(PosixCBase->flags & PRETEND_CHILD)
    {
        struct vfork_data *udata = PosixCBase->vfork_data;
        et = GetETask(udata->child);
    }
    else
        /* Every thread of the process answers the id of the task that
           runs its program, which kill() takes. */
        return __posixc_sig_pid();
    assert(et);
    return (pid_t) et->et_UniqueID;
} /* getpid */
