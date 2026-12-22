/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/tasks.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#ifndef __KERNEL_NOLIBBASE__
#define __KERNEL_NOLIBBASE__
#endif
#include <proto/kernel.h>
#include <resources/task.h>

#include "etask.h"

#include "task_intern.h"

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH2(BOOL, SetTaskChildAffinity,

/*  SYNOPSIS */
        AROS_LHA(struct Task *, task, A0),
        AROS_LHA(APTR, affinity, A1),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 28, Task)

/*  FUNCTION
        Set the CPUs that the tasks started by a task from now on may run
        on, without changing the CPUs of the task itself.

    INPUTS
        task     - The task, or NULL for the calling task.
        affinity - A KrnAllocCPUMask() mask, TASKAFFINITY_ANY for every
                   CPU, or NULL: children then start with the task's own
                   mask again. The mask is copied; the caller keeps it.

    RESULT
        TRUE if the setting was changed, FALSE otherwise.

    NOTES
        A program whose main task has to stay on the boot CPU (it calls
        code that relies on Forbid() keeping other tasks out) can send its
        worker threads to the other CPUs this way: the threads its
        libraries start later follow, which a one-time SetTaskAffinity()
        of the threads present cannot do.

        Only the task's direct children are affected; they start with the
        given mask and pass their own mask on.

        A mask naming no online CPU is rejected. Always fails on non-SMP
        builds.

    EXAMPLE

    BUGS

    SEE ALSO
        SetTaskAffinity(), KrnAllocCPUMask(), KrnGetCPUMask()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    struct IntETask *iet;
    APTR old, fresh = NULL;
    int i, count;

    if (!task)
        task = FindTask(NULL);

    if (!task || !(task->tc_Flags & TF_ETASK) || !task->tc_UnionETask.tc_ETask)
        return FALSE;

    iet = IntETask(task->tc_UnionETask.tc_ETask);
    count = KrnGetCPUCount();

    if (affinity && (IPTR)affinity != TASKAFFINITY_ANY)
    {
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity)
#ifdef EXEC_CPU_ONLINE
                && EXEC_CPU_ONLINE(i)
#endif
               )
                break;

        if (i == count)
        {
            D(bug("[TaskRes] %s: mask names no online CPU\n", __func__);)
            return FALSE;
        }

        if (!(fresh = KrnAllocCPUMask()))
            return FALSE;
        KrnClearCPUMask(fresh);
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity))
                KrnGetCPUMask(i, fresh);
    }
    else if (affinity)
        fresh = (APTR)TASKAFFINITY_ANY;

    /* InitETask() copies the mask under this lock: the old one can go once
     * it is unpublished. */
    Disable();
    EXEC_SPINLOCK_LOCK(&iet->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
    old = (APTR)iet->iet_ChildAffinity;
    iet->iet_ChildAffinity = fresh;
    EXEC_SPINLOCK_UNLOCK(&iet->iet_TaskLock);
    Enable();

    if (old && (IPTR)old != TASKAFFINITY_ANY)
        KrnFreeCPUMask(old);

    return TRUE;
#else
    (void)task;
    (void)affinity;

    return FALSE;
#endif

    AROS_LIBFUNC_EXIT

} /* SetTaskChildAffinity */
