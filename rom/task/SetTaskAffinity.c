/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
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

        AROS_LH2(BOOL, SetTaskAffinity,

/*  SYNOPSIS */
        AROS_LHA(struct Task *, task,     A0),
        AROS_LHA(APTR,          affinity, A1),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 21, Task)

/*  FUNCTION
        Change the set of CPUs a task may run on.

    INPUTS
        task     - The task to modify, or NULL for the calling task.
        affinity - A KrnAllocCPUMask() mask, or TASKAFFINITY_ANY for
                   every CPU, those that come online later included.
                   The mask is copied; the caller keeps it.

    RESULT
        TRUE if the affinity was changed, FALSE otherwise.

    NOTES
        A NULL mask, or one naming no online CPU, is rejected.

        A task running on an excluded CPU moves at that CPU's next
        scheduling point.

        Always fails on non-SMP builds.

    EXAMPLE

    BUGS

    SEE ALSO
        QueryTaskTagList(), KrnAllocCPUMask(), KrnGetCPUMask()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    struct IntETask *iet;
    APTR cur, fresh = NULL;
    BOOL any = ((IPTR)affinity == TASKAFFINITY_ANY);
    IPTR owner = 0;
    BOOL kick = FALSE;
    int i, count;

    if (!task)
        task = FindTask(NULL);

    if (!task || !(task->tc_Flags & TF_ETASK) || !task->tc_UnionETask.tc_ETask ||
        !affinity)
        return FALSE;

    iet = IntETask(task->tc_UnionETask.tc_ETask);
    count = KrnGetCPUCount();

    if (!any)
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
    }

    /* The scheduler reads a task's mask without its lock, so an allocated
     * mask is rewritten in place and only freed with the task. TASKAFFINITY_ANY
     * is published as such: rewritten in place it would name only the CPUs
     * online now, and a handler that declares it at boot, before the other
     * CPUs start, stayed on the boot CPU for good. The mask it replaces is
     * kept as the spare, which the next mask reuses. A task without either
     * gets a fresh mask, allocated before taking the lock. */
    cur = (APTR)iet->iet_CpuAffinity;
    if (!any && (!cur || (IPTR)cur == TASKAFFINITY_ANY))
    {
        if (!(fresh = KrnAllocCPUMask()))
            return FALSE;
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity))
                KrnGetCPUMask(i, fresh);
    }

    Disable();
    EXEC_SPINLOCK_LOCK(&iet->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);

    cur = (APTR)iet->iet_CpuAffinity;
    if (any)
    {
        if (cur && (IPTR)cur != TASKAFFINITY_ANY && !iet->iet_SpareAffinity)
            iet->iet_SpareAffinity = cur;
        iet->iet_CpuAffinity = cur = (APTR)TASKAFFINITY_ANY;
    }
    else if (cur && (IPTR)cur != TASKAFFINITY_ANY)
    {
        KrnClearCPUMask(cur);
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity))
                KrnGetCPUMask(i, cur);
    }
    else
    {
        APTR spare = (APTR)iet->iet_SpareAffinity;

        /* No reader can hold the spare long enough to mind its new bits. */
        if (spare)
        {
            iet->iet_SpareAffinity = NULL;
            KrnClearCPUMask(spare);
            for (i = 0; i < count; i++)
                if (KrnCPUInMask(i, affinity))
                    KrnGetCPUMask(i, spare);
            cur = spare;
        }
        else
        {
            cur = fresh;
            fresh = NULL;
        }
        if (cur)
            iet->iet_CpuAffinity = cur;
        else
            cur = (APTR)iet->iet_CpuAffinity;
    }

    if ((IPTR)cur != TASKAFFINITY_ANY && task->tc_State == TS_RUN)
    {
        owner = iet->iet_CpuNumber;
        kick = !KrnCPUInMask(owner, cur);
    }

    EXEC_SPINLOCK_UNLOCK(&iet->iet_TaskLock);
    Enable();

    /* The spare served, or another SetTaskAffinity() won: never published */
    if (fresh)
        KrnFreeCPUMask(fresh);

    if (kick)
    {
#ifdef EXEC_AFFINITY_RESCHEDULE
        EXEC_AFFINITY_RESCHEDULE(owner, cur);
#else
        KrnScheduleCPU(cur);
#endif
    }

    return TRUE;
#else
    (void)task;
    (void)affinity;

    return FALSE;
#endif

    AROS_LIBFUNC_EXIT

} /* SetTaskAffinity */
