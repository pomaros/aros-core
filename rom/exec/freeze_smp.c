/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL) Version 1.1.

    Desc: The machine-wide task freeze on an SMP build.

    The uniprocessor freeze walks the ready and wait lists under Disable().
    On SMP the run lists are changed in kernel context only, so the moves
    are the scheduler's: exec asks for them with krnSysCallReschedTask(),
    with the states TS_FROZEN and TS_THAW, for one task or (task == NULL)
    for all of them. What is left here is to say when a freeze is complete:

    - A task running on another CPU cannot be moved. The scheduler marks it
      IETF_FREEZE_PENDING, and freezes it when its CPU next switches it
      away. This file asks that CPU to reschedule.
    - Tasks keep moving while the freeze runs (a waiting task woken by an
      interrupt, a running one that calls Wait()), so the request is
      repeated until nothing that should stop is left running or ready. A
      frozen task never runs and Signal() never readies one, so the
      rounds converge.

    When they do not converge in time (a task that stays in Forbid() on
    another CPU), everything frozen so far is thawed and the freeze is
    refused, as on a port that cannot freeze at all: one whose
    exec_platform.h has no TS_THAW.
*/

#include <aros/debug.h>
#include <exec/execbase.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <proto/kernel.h>

#include "exec_intern.h"
#include "etask.h"
#include "freeze_smp.h"

#if defined(__AROSEXEC_SMP__)

#if defined(TS_THAW) && defined(krnSysCallReschedTask)

#define FREEZE_ROUNDS       20000   /* rounds before the freeze is refused */
#define FREEZE_PAUSE        2000    /* pauses between two rounds           */

static void freeze_pause(void)
{
    volatile int i;

    for (i = 0; i < FREEZE_PAUSE; ++i)
        ;
}

/* The same test the scheduler makes: every task but the caller and the
 * ones that asked to be left alone. */
static BOOL freeze_candidate(struct Task *task, struct Task *self)
{
    struct IntETask *iet;

    if (task == self || !(task->tc_Flags & TF_ETASK) || !(iet = GetIntETask(task)))
        return FALSE;
    return !(__atomic_load_n(&iet->iet_FreezeFlags, __ATOMIC_ACQUIRE) & IETF_FREEZE_EXEMPT);
}

/*
 * Look at the lists after a round. Returns whether a task that should stop
 * can still run, with the CPUs that run one in mask[0]; *frozen is the
 * number of frozen tasks.
 */
static BOOL freeze_survey(struct Task *self, ULONG *mask, ULONG *frozen)
{
    struct Task *task;
    BOOL busy = FALSE;
    unsigned int __if = EXEC_IRQFIQ_DISABLE();

    *frozen = 0;

    /* The scheduler's order: TaskRunning, TaskReady, TaskWait, TaskSpinning */
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&PrivExecBase(SysBase)->TaskRunning, task)
    {
        if (freeze_candidate(task, self))
        {
            ULONG cpu = GetIntETask(task)->iet_CpuNumber;

            if (mask && (cpu < 32))
                mask[0] |= 1UL << cpu;
            busy = TRUE;
        }
    }
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&SysBase->TaskReady, task)
    {
        if (freeze_candidate(task, self))
            busy = TRUE;
    }
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&SysBase->TaskWait, task)
    {
        if (task->tc_State == TS_FROZEN)
            (*frozen)++;
        else if (freeze_candidate(task, self))
            busy = TRUE;
    }
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskSpinningLock, NULL, SPINLOCK_MODE_READ);
    /* A task that waits for a lock becomes ready when it is released */
    ForeachNode(&PrivExecBase(SysBase)->TaskSpinning, task)
    {
        if (freeze_candidate(task, self))
            busy = TRUE;
    }
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskSpinningLock);
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskWaitSpinLock);
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskReadySpinLock);
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock);

    EXEC_IRQFIQ_RESTORE(__if);

    return busy;
}

static void wake_cpus(void)
{
    KrnScheduleCPU((void *)TASKAFFINITY_ALL_BUT_SELF);
}

ULONG exec_ThawAllSMP(void)
{
    ULONG thawed;

    (void)freeze_survey(NULL, NULL, &thawed);

    /* Every frozen task, and every mark a running one still carries */
    krnSysCallReschedTask(NULL, TS_THAW);

    if (thawed)
    {
        wake_cpus();
        Reschedule();
    }
    return thawed;
}

ULONG exec_FreezeAllSMP(void)
{
    struct Task *self = GET_THIS_TASK;
    ULONG before, frozen;
    int round;

    /* Tasks that FreezeTask() stopped one by one are not counted */
    (void)freeze_survey(self, NULL, &before);

    for (round = 0; round < FREEZE_ROUNDS; ++round)
    {
        ULONG mask[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

        krnSysCallReschedTask(NULL, TS_FROZEN);

        if (!freeze_survey(self, mask, &frozen))
        {
            D(bug("[Exec] FreezeTasks: %lu tasks frozen in %d rounds\n", frozen - before, round + 1));
            return (frozen > before) ? (frozen - before) : 0;
        }

        /* The CPUs that run a marked task: they freeze it as they switch */
        if (mask[0])
            KrnScheduleCPU(mask);
        freeze_pause();
    }

    D(bug("[Exec] FreezeTasks: no convergence, thawing\n"));
    exec_ThawAllSMP();
    return FREEZE_UNSUPPORTED;
}

BOOL exec_FreezeOneSMP(struct Task *task)
{
    struct IntETask *iet;
    int round;

    if (task == NULL || task == GET_THIS_TASK || !(task->tc_Flags & TF_ETASK) ||
        (iet = GetIntETask(task)) == NULL)
        return FALSE;

    for (round = 0; round < FREEZE_ROUNDS; ++round)
    {
        ULONG mask[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        ULONG state;

        krnSysCallReschedTask(task, TS_FROZEN);

        state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);
        if (state == TS_FROZEN)
            return TRUE;

        if (state == TS_RUN)
        {
            /* Marked: its CPU freezes it when it switches it away */
            if (iet->iet_CpuNumber < 32)
                mask[0] = 1UL << iet->iet_CpuNumber;
            KrnScheduleCPU(mask);
        }
        else if ((state != TS_READY) && (state != TS_WAIT) && (state != TS_SPIN))
        {
            /* New, or on its way out: not a task that can be frozen */
            break;
        }
        /* else it moved between the request and the look: ask again */

        freeze_pause();
    }

    /* Take back a mark that was not acted on */
    krnSysCallReschedTask(task, TS_THAW);
    return FALSE;
}

BOOL exec_ThawOneSMP(struct Task *task)
{
    BOOL thawed;

    if (task == NULL || !(task->tc_Flags & TF_ETASK))
        return FALSE;

    thawed = (__atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE) == TS_FROZEN);

    /* Also takes back the mark of a task that has not stopped yet */
    krnSysCallReschedTask(task, TS_THAW);

    if (thawed)
    {
        wake_cpus();
        Reschedule();
    }
    return thawed;
}

#else /* no TS_THAW: this port's scheduler cannot freeze */

ULONG exec_FreezeAllSMP(void)
{
    return FREEZE_UNSUPPORTED;
}

ULONG exec_ThawAllSMP(void)
{
    return 0;
}

BOOL exec_FreezeOneSMP(struct Task *task)
{
    (void)task;
    return FALSE;
}

BOOL exec_ThawOneSMP(struct Task *task)
{
    (void)task;
    return FALSE;
}

#endif /* TS_THAW */

#endif /* __AROSEXEC_SMP__ */
