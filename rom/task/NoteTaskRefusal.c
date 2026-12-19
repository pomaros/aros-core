/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 */
#include <proto/exec.h>
#include "task_intern.h"
#include <refusal.h>

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH1(VOID, NoteTaskRefusal,

/*  SYNOPSIS */
        AROS_LHA(const struct TaskRefusal *, refusal, A0),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 25, Task)

/*  FUNCTION
        Records that the system refused something to the calling task. The
        component that refuses calls it, in the context of the task it
        refuses; the program that started the task reads the record when the
        task ends in failure (ReadTaskRefusals()).

    INPUTS
        refusal - what was refused, see resources/task_refusal.h. Copied.

    NOTES
        Record what decides whether a program can run. A file that is not
        found, or a request the caller is expected to retry, is not a refusal.

    SEE ALSO
        ReadTaskRefusals(), DescribeTaskRefusal()

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    if (refusal)
        refusal_Note(FindTask(NULL), refusal);

    AROS_LIBFUNC_EXIT
}
