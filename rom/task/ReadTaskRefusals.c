/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 */
#include <proto/exec.h>
#include "task_intern.h"
#include <refusal.h>

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH3(ULONG, ReadTaskRefusals,

/*  SYNOPSIS */
        AROS_LHA(struct TaskRefusal *, buffer, A0),
        AROS_LHA(ULONG, count, D0),
        AROS_LHA(ULONG, flags, D1),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 26, Task)

/*  FUNCTION
        Copies what the system last refused to the calling task, oldest first.

        A program launcher that runs a command on its own process clears the
        record before the command (buffer NULL, TRRF_CLEAR) and reads it when
        the command returns a failure. A launcher that creates a process reads
        the record from that process, in its exit code.

    INPUTS
        buffer - receives up to count entries; may be NULL.
        count  - entries the buffer holds.
        flags  - TRRF_CLEAR forgets the record after the copy.

    RESULT
        The number of refusals the task holds, at most TASK_REFUSAL_COUNT. It
        is not limited by count.

    SEE ALSO
        NoteTaskRefusal(), DescribeTaskRefusal()

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    return refusal_Read(FindTask(NULL), buffer, count, (flags & TRRF_CLEAR) != 0);

    AROS_LIBFUNC_EXIT
}
