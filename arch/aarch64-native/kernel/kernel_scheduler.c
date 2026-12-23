/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <exec/lists.h>
#include <proto/exec.h>
#include <proto/kernel.h>

#include <asm/cpu.h>

//#include <kernel_base.h>
struct KernelBase;
#include <kernel_debug.h>
#include <kernel_scheduler.h>
#include <kernel_syscall.h>

#include <kernel_cpu.h>

#define AROS_NO_ATOMIC_OPERATIONS
#include <exec_platform.h>

#include <aros/types/spinlock_s.h>

#include <etask.h>

#undef bug
#include "exec_intern.h"
#undef bug
#include <kernel_intern.h>

#define DSCHED(x)

/*
 * A platform that builds this file under its own name sets these first:
 *
 * CORE_SCHEDULER_BUG(...)          - its console, where bug() is not usable.
 * CORE_SCHEDULER_TIME_US()         - its microsecond clock, with
 * CORE_SCHEDULER_TIME_AVAILABLE().
 * CORE_SCHEDULER_RESUME_CPU(task)  - the one CPU a saved context may resume
 *                                    on, or -1 for any (SMP).
 * CORE_SCHEDULER_PARK(task,commit) - TRUE when the platform has a reason of
 *                                    its own to keep the task from running;
 *                                    with commit set the task is about to be
 *                                    put on the wait list for it (SMP).
 */
#ifndef CORE_SCHEDULER_BUG
#define CORE_SCHEDULER_BUG(...) bug(__VA_ARGS__)
#endif

#ifndef CORE_SCHEDULER_TIME_US
#define CORE_SCHEDULER_TIME_US() __arm_arosintern.ARMI_GetTime()
#define CORE_SCHEDULER_TIME_AVAILABLE() (__arm_arosintern.ARMI_GetTime != NULL)
#endif

#if defined(__AROSEXEC_SMP__)
extern int AROS_SLIB_ENTRY(KrnIsSuper, Kernel, 13)(void);
#endif


/* When the last CPU-usage window was closed (microseconds). */
static ULONG core_TaskUsageStamp = 0;

#if defined(__AROSEXEC_SMP__)
/* iet_CpuAffinity is a cpumask buffer or the TASKAFFINITY_ANY sentinel,
 * never a raw bitmask. NULL is invalid and matches no CPU - masks only
 * count once exec has given every task one (EXECF_CPUAffinity). */
static inline BOOL core_AffinityMatch(struct Task *t, uint32_t cpumask)
{
    void *aff;

#ifdef CORE_SCHEDULER_RESUME_CPU
    /* A context saved inside an access to one CPU's scheduler state resumes
     * there, whatever the affinity says since. */
    {
        int cpu = CORE_SCHEDULER_RESUME_CPU(t);

        if (cpu >= 0)
            return cpumask == (1U << cpu);
    }
#endif
    if (!(PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity))
        return TRUE;

    aff = (void *)(IPTR)GetIntETask(t)->iet_CpuAffinity;
    if ((IPTR)aff == TASKAFFINITY_ANY)
        return TRUE;
    if (!aff || (IPTR)aff == TASKAFFINITY_ALL_BUT_SELF)
        return FALSE;

    return (((uint32_t *)aff)[0] & cpumask) != 0;
}

/* The trace's pending wakes record the woken task's mask and offer */
#include "stalltrace.h"

/* Runlist spinlock guarding a task in this state; NULL if it has no runlist. */
static inline spinlock_t *core_TaskListSpinLock(ULONG state)
{
    switch (state)
    {
        case TS_RUN:
            return &PrivExecBase(SysBase)->TaskRunningSpinLock;
        case TS_READY:
            return &PrivExecBase(SysBase)->TaskReadySpinLock;
        case TS_WAIT:
        case TS_FROZEN:     /* a frozen task is kept on the wait list */
            return &PrivExecBase(SysBase)->TaskWaitSpinLock;
        case TS_SPIN:
            return &PrivExecBase(SysBase)->TaskSpinningLock;
        default:
            return NULL;
    }
}

/* FreezeTasks() found the task running on another CPU and left it a mark */
static inline BOOL core_FreezePending(struct Task *task)
{
    struct IntETask *iet = GetIntETask(task);

    return iet && (__atomic_load_n(&iet->iet_FreezeFlags, __ATOMIC_ACQUIRE) & IETF_FREEZE_PENDING);
}

/*
 * Put a task before the ready tasks of its own priority. The caller holds
 * the TaskReady lock for writing.
 */
static inline void core_EnqueueReadyFirst(struct Task *task)
{
    struct Node *next;

    ForeachNode(&SysBase->TaskReady, next)
    {
        if (next->ln_Pri <= task->tc_Node.ln_Pri)
            break;
    }
    /* Before next; at the tail when the walk ran off the list */
    Insert(&SysBase->TaskReady, &task->tc_Node, next->ln_Pred);
}

/*
 * Is the task this CPU would run next of higher priority than `task`?
 * The caller holds the TaskReady lock.
 */
static inline BOOL core_HigherPriorityReady(struct Task *task, uint32_t cpumask)
{
    struct Task *next;

    for (next = (struct Task *)GetHead(&SysBase->TaskReady); next != NULL;
         next = (struct Task *)GetSucc(next))
    {
        if (core_AffinityMatch(next, cpumask))
            return next->tc_Node.ln_Pri > task->tc_Node.ln_Pri;
    }
    return FALSE;
}

/*
 * Wake-up preemption. A task that left Wait (IETF_WOKEN) is first among the
 * ready tasks of its priority; it also takes the CPU from a running task of
 * the same priority that has had it for this long, instead of waiting for
 * that task's quantum to end. Without it a handler woken by a request waits
 * tens of milliseconds whenever every CPU computes. The preempted task
 * keeps what is left of its quantum for its next turn, and the woken one
 * runs on what is left of its own, so tasks that wake each other do not
 * keep the CPU from the ones that compute.
 */
#define CORE_SCHEDULER_WAKE_PREEMPT_US 500
static UQUAD core_dispatched_us[32];

static inline BOOL core_WakePreempts(struct Task *next, struct Task *running, int cpunum)
{
    struct IntETask *iet = GetIntETask(next);

    return iet && (cpunum < 32) &&
        (next->tc_Node.ln_Pri == running->tc_Node.ln_Pri) &&
        (__atomic_load_n(&iet->iet_FreezeFlags, __ATOMIC_ACQUIRE) & IETF_WOKEN) &&
        CORE_SCHEDULER_TIME_AVAILABLE() &&
        (CORE_SCHEDULER_TIME_US() - core_dispatched_us[cpunum] >= CORE_SCHEDULER_WAKE_PREEMPT_US);
}

/*
 * A task that leaves Wait goes before the ready tasks of its priority,
 * marked until it has run. The caller holds the TaskReady lock for writing.
 */
static inline void core_EnqueueWoken(struct Task *task)
{
    if (GetIntETask(task))
    {
        __atomic_fetch_or(&GetIntETask(task)->iet_FreezeFlags, IETF_WOKEN, __ATOMIC_RELEASE);
        core_EnqueueReadyFirst(task);
    }
    else
        Enqueue(&SysBase->TaskReady, &task->tc_Node);
    core_Trace(STALL_WAKE, task, TS_READY, GetIntETask(task) ? STALL_FIRST : 0);
}

/* Check if the currently running task on this cpu should be rescheduled */
BOOL core_Schedule(void)
{
    int cpunum = GetCPUNumber();
    uint32_t cpumask = (1U << cpunum);
    struct Task *task = GET_THIS_TASK;
    BOOL corereschedule = TRUE;

    DSCHED(bug("[Kernel:%02d] core_Schedule()\n", cpunum));

    FLAG_SCHEDSWITCH_CLEAR;

    /* The last task was evicted: there is none to schedule away from */
    if (FLAG_SCHEDEVICT_ISSET)
        return FALSE;

    if ((task->tc_State == TS_TOMBSTONED) || (task->tc_State == TS_REMOVED))
    {
        /* always let finalising tasks finish... */
        corereschedule = FALSE;
    }
    /*
     * A running task that is to be frozen, or that the platform wants off
     * its CPU, is switched whatever else is ready: core_Switch() puts it on
     * the wait list.
     */
    else if ((task->tc_State == TS_RUN) && core_FreezePending(task))
        corereschedule = TRUE;
#ifdef CORE_SCHEDULER_PARK
    else if ((task->tc_State == TS_RUN) && CORE_SCHEDULER_PARK(task, FALSE))
        corereschedule = TRUE;
#endif
#ifdef CORE_SCHEDULER_LEFT_TARGET
    /* The owner was excluded while running. Even with an empty ready
     * list it must save and publish the task for its new CPU. A saved
     * scheduler context still resumes locally via core_AffinityMatch. */
    else if (task->tc_State == TS_RUN && GetIntETask(task) &&
             !core_AffinityMatch(task, cpumask))
        corereschedule = TRUE;
#endif
    /* If task has pending exception, reschedule it so that the dispatcher may handle the exception */
    else if (!(task->tc_Flags & TF_EXCEPT))
    {
        /* The run list locks are taken with interrupts off, everywhere */
        unsigned int __if = EXEC_IRQFIQ_DISABLE();

        KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL,
                    SPINLOCK_MODE_READ);

        /* Is the TaskReady empty? If yes, then the running task is the only one. Let it work */
        if (IsListEmpty(&SysBase->TaskReady))
            corereschedule = FALSE;
        else
        {
            struct Task *nexttask;
            /*
                    If there are tasks ready for this cpu that have equal or lower priority,
                    and the current task has used its alloted time - reschedule so they can run
                */
            for (nexttask = (struct Task *)GetHead(&SysBase->TaskReady); nexttask != NULL; nexttask = (struct Task *)GetSucc(nexttask))
            {
                if (core_AffinityMatch(nexttask, cpumask))
                {
                    if ((task->tc_State != TS_SPIN) &&
                        (nexttask->tc_Node.ln_Pri <= task->tc_Node.ln_Pri))
                    {
                        /* If the running task did not used it's whole quantum yet, let it work */
                        if (!FLAG_SCHEDQUANTUM_ISSET && !core_WakePreempts(nexttask, task, cpunum))
                            corereschedule = FALSE;
                    }
                    break;
                }
            }
        }

        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
        EXEC_IRQFIQ_RESTORE(__if);
    }

    /* A task that spins for a lock and is not switched away simply tries again */
    if ((!corereschedule) && (task->tc_State == TS_SPIN))
        task->tc_State = TS_RUN;

    DSCHED
        (
            if (corereschedule)
                CORE_SCHEDULER_BUG("[Kernel:%02d] '%s' @ 0x%p needs rescheduled ..\n", cpunum, task->tc_Node.ln_Name, task);
        )

    return corereschedule;
}

/*
    Switch the currently running task on this cpu:
    if it is running, switch it to the ready state;
    if Wait() asked for it to be parked, to the wait state;
    if exec has set TS_SPIN, to the spinning list.

    A task's state and the list it is on change together, under the locks
    of both lists. The locks are always taken in the order TaskRunning,
    TaskReady, TaskWait, TaskSpinning, so no CPU ever finds a state that
    names a list the task is not on.
*/
void core_Switch(void)
{
    int cpunum = GetCPUNumber();
    struct Task *task = GET_THIS_TASK;
    ULONG showAlert = 0;
    ULONG newState;
    spinlock_t *toLock;
    struct List *toList;
    BOOL park;
    unsigned int __if;

    DSCHED(bug("[Kernel:%02d] core_Switch(%08x)\n", cpunum, task->tc_State));

    /* Wait() asked for the task to be parked. The request is for this switch only. */
    park = FLAG_SCHEDPARK_ISSET;
    if (park)
        FLAG_SCHEDPARK_CLEAR;

    /* The last task was evicted, and may be freed: nothing to switch from */
    if (FLAG_SCHEDEVICT_ISSET)
        return;

    if ((!task) || (task->tc_State == TS_INVALID) || (task->tc_State == TS_TOMBSTONED))
    {
        /* Nothing to switch away from, or already off every list */
        return;
    }

    /* Every outgoing task: Wait() switches away holding a Disable() level. */
    task->tc_IDNestCnt = IDNESTCOUNT_GET;

    /* Carry the unused slice with the task, or a task preempted more
     * often than the heartbeat ticks never expires its quantum. */
    if (GetIntETask(task))
        GetIntETask(task)->iet_QuantumLeft = SCHEDELAPSED_GET;

    DSCHED(bug("[Kernel:%02d] Switching away from '%s' @ 0x%p\n", cpunum, task->tc_Node.ln_Name, task));

    /* The task's own hook is called with no lock held */
    if ((task->tc_State == TS_RUN) && !park && (task->tc_Flags & TF_SWITCH))
        AROS_UFC1NR(void, task->tc_Switch, AROS_UFCA(struct ExecBase *, SysBase, A6));

    /* The run list locks are taken with interrupts off, everywhere */
    __if = EXEC_IRQFIQ_DISABLE();

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL,
                SPINLOCK_MODE_WRITE);

    /* Under the lock of the list it is on, the state cannot change any more */
    newState = task->tc_State;
    if ((newState == TS_TOMBSTONED) || (newState == TS_INVALID))
    {
        /* Removed by another CPU in the meantime, and off TaskRunning */
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);
        EXEC_IRQFIQ_RESTORE(__if);
        return;
    }

    if (newState == TS_REMOVED)
        newState = TS_TOMBSTONED;
    else if (park && (newState == TS_RUN))
        newState = TS_WAIT;
    else if ((newState != TS_WAIT) && (newState != TS_SPIN))
        newState = TS_READY;

#ifdef CORE_SCHEDULER_PARK
    /*
     * The platform's reasons are set and taken away under the TaskRunning
     * lock, held here until the task is on the wait list: whoever takes the
     * last one away finds it either still running or waiting.
     */
    if ((newState == TS_READY) && CORE_SCHEDULER_PARK(task, TRUE))
        newState = TS_WAIT;
#endif

    /* if the current task has gone out of stack bounds, suspend it to prevent further damage to the system */
    if (task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper)
    {
        CORE_SCHEDULER_BUG("[Kernel:%02d] '%s' @ 0x%p went out of stack limits\n", cpunum, task->tc_Node.ln_Name, task);
        CORE_SCHEDULER_BUG("[Kernel:%02d]  - Lower 0x%p, upper 0x%p, SP 0x%p\n", cpunum, task->tc_SPLower, task->tc_SPUpper, task->tc_SPReg);

        if (newState != TS_TOMBSTONED)
        {
            task->tc_SigWait    = 0;
            newState            = TS_WAIT;
            showAlert           = AN_StackProbe;
        }
    }

    /*
     * Marked by FreezeTasks() while it ran here: it is frozen where it
     * would have gone, and ThawTasks() sends it there. The mark is set
     * under the TaskRunning lock, so it is either seen here or the task
     * is found on its list afterwards.
     */
    if (((newState == TS_READY) || (newState == TS_WAIT)) && GetIntETask(task) &&
        (__atomic_fetch_and(&GetIntETask(task)->iet_FreezeFlags, (UBYTE)~IETF_FREEZE_PENDING,
                            __ATOMIC_ACQ_REL) & IETF_FREEZE_PENDING))
    {
        GetIntETask(task)->iet_FrozenState = newState;
        newState = TS_FROZEN;
    }

#ifdef CORE_SCHEDULER_SAMPLE
    if (newState == TS_READY || newState == TS_WAIT)
        CORE_SCHEDULER_SAMPLE(task, cpunum);
#endif

    switch (newState)
    {
        case TS_READY:
            toLock = &PrivExecBase(SysBase)->TaskReadySpinLock;
            toList = &SysBase->TaskReady;
            break;
        case TS_WAIT:
        case TS_FROZEN:
            toLock = &PrivExecBase(SysBase)->TaskWaitSpinLock;
            toList = &SysBase->TaskWait;
            break;
        case TS_SPIN:
            toLock = &PrivExecBase(SysBase)->TaskSpinningLock;
            toList = &PrivExecBase(SysBase)->TaskSpinning;
            break;
        default:
            toLock = NULL;
            toList = NULL;
            break;
    }

    Remove(&task->tc_Node);

    if (toLock)
    {
        KrnSpinLock(toLock, NULL, SPINLOCK_MODE_WRITE);
        task->tc_State = newState;
        /*
         * A task preempted by a higher priority one keeps its turn: it goes
         * before the ready tasks of its priority. Queued behind them, a
         * task preempted by the handler it had just signalled waited for
         * every task of its priority, a whole quantum each, for an answer
         * that took microseconds. A task whose quantum is over, or that
         * gives the CPU to an equal, queues at the tail.
         */
        if ((newState == TS_READY) && !FLAG_SCHEDQUANTUM_ISSET &&
            core_HigherPriorityReady(task, 1U << cpunum))
        {
            core_EnqueueReadyFirst(task);
            core_Trace(STALL_SWITCH, task, newState, STALL_FIRST);
        }
        else
        {
            Enqueue(toList, &task->tc_Node);
            core_Trace(STALL_SWITCH, task, newState, FLAG_SCHEDQUANTUM_ISSET ? STALL_QUANTUM : 0);
        }
        /*
         * From here the task is the other CPUs' as well: one of them can run
         * it, and it can end and be freed, before this CPU has dispatched
         * another. core_Dispatch() must not look at it again. (A spinning
         * task is this CPU's to try again.)
         */
        if (newState != TS_SPIN)
            FLAG_SCHEDEVICT_SET;
        KrnSpinUnLock(toLock);
    }
    else
    {
        /* The task is on no list any more */
        task->tc_State = newState;
    }

    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);

    EXEC_IRQFIQ_RESTORE(__if);

    if (showAlert)
        Alert(showAlert);
}

/* Dispatch a "new" ready task on this cpu */
struct Task *core_Dispatch(void)
{
    struct Task *newtask;
#ifdef CORE_SCHEDULER_PARK
    struct Task *nexttask;
#endif
    struct Task *task = GET_THIS_TASK;
    BOOL fromReady = FALSE;
#ifdef CORE_SCHEDULER_LEFT_TARGET
    struct Task *departing = NULL, *last = task;
    /* An idle CPU to tell about a task left on TaskReady, or -1 */
    int kick = -1;
#endif
    int cpunum = GetCPUNumber();
    uint32_t cpumask = (1U << cpunum);
    /* The run list locks are taken with interrupts off, everywhere.
     * Nestable across the recursive call below. */
    unsigned int __if = EXEC_IRQFIQ_DISABLE();

    DSCHED(bug("[Kernel:%02d] core_Dispatch()\n", cpunum));

    /*
     * The task leaves TaskReady, becomes TS_RUN and is put on TaskRunning
     * in one step, under both locks. From then on it belongs to this CPU,
     * and other CPUs send their requests for it here, so they are told
     * where "here" is before they can see TS_RUN.
     */
    /* A task that has left this CPU is not looked at again: another one may
     * run it, or its memory may be gone */
    if (FLAG_SCHEDEVICT_ISSET)
        task = NULL;

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL,
                SPINLOCK_MODE_WRITE);
    KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL,
                SPINLOCK_MODE_WRITE);

#ifdef CORE_SCHEDULER_PARK
    for (newtask = (struct Task *)GetHead(&SysBase->TaskReady); newtask != NULL; newtask = nexttask)
    {
        nexttask = (struct Task *)GetSucc(newtask);
#else
    for (newtask = (struct Task *)GetHead(&SysBase->TaskReady); newtask != NULL; newtask = (struct Task *)GetSucc(newtask))
    {
#endif
        if (core_AffinityMatch(newtask, cpumask))
        {
#ifdef CORE_SCHEDULER_PARK
            /*
             * A signal made it ready, but the platform still has a reason
             * to keep it from running: it goes back to the wait list.
             */
            if (CORE_SCHEDULER_PARK(newtask, TRUE))
            {
                Remove(&newtask->tc_Node);
                core_Trace(STALL_CANCEL, newtask, TS_WAIT, 0);
                /* It waits again: no longer a task that has just woken */
                if (GetIntETask(newtask))
                    __atomic_fetch_and(&GetIntETask(newtask)->iet_FreezeFlags, (UBYTE)~IETF_WOKEN, __ATOMIC_RELEASE);
                KrnSpinLock(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL,
                            SPINLOCK_MODE_WRITE);
                newtask->tc_State = TS_WAIT;
                Enqueue(&SysBase->TaskWait, &newtask->tc_Node);
                KrnSpinUnLock(&PrivExecBase(SysBase)->TaskWaitSpinLock);
                continue;
            }
#endif
#ifdef CORE_SCHEDULER_PLACE
            newtask = CORE_SCHEDULER_PLACE(newtask, cpunum, &kick);
#endif
            Remove(&newtask->tc_Node);
            if (GetIntETask(newtask))
                GetIntETask(newtask)->iet_CpuNumber = cpunum;
            __atomic_store_n(&newtask->tc_State, TS_RUN, __ATOMIC_RELEASE);
            SET_THIS_TASK_LOCKED(newtask);
            core_Trace(STALL_RUN, newtask, TS_RUN, 0);
            FLAG_SCHEDEVICT_CLEAR;
            fromReady = TRUE;
            break;
        }
#ifdef CORE_SCHEDULER_LEFT_TARGET
        /* The address alone is compared: this one is on the list */
        else if (newtask == last)
            departing = newtask;
#endif
    }

#ifdef CORE_SCHEDULER_LEFT_TARGET
    /* If we are going idle, only offer the task we just relinquished.
     * Its ready-list membership was checked under both locks above. */
    if (!newtask && departing)
    {
        kick = CORE_SCHEDULER_LEFT_TARGET(departing, cpunum);
        if (kick >= 0)
            core_Trace(STALL_OFFER, departing, kick, 0);
    }
#endif
#ifdef CORE_SCHEDULER_LEFT_TARGET
    /*
     * Several tasks may have been woken for this CPU to take, and it takes
     * one. The others were offered to nobody: without this they wait for it
     * to end, or for an idle CPU's tick.
     */
    if (newtask != NULL)
    {
        struct Task *left;

        for (left = (struct Task *)GetHead(&SysBase->TaskReady); left != NULL && kick < 0;
             left = (struct Task *)GetSucc(left))
        {
            kick = CORE_SCHEDULER_LEFT_TARGET(left, cpunum);
            if (kick >= 0)
                core_Trace(STALL_OFFER, left, kick, 0);
        }
    }
#endif

    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);

#ifdef CORE_SCHEDULER_LEFT_TARGET
    if (kick >= 0)
        CORE_SCHEDULER_KICK(kick);
#endif

    /*
     * Nothing on TaskReady for this CPU: carry on with the outgoing task
     * if it is still ours. One that core_Switch() put on TaskReady or
     * TaskWait is not (FLAG_SCHEDEVICT, above): another CPU may have run it
     * since, and it can be in any state there. One that was found ending on
     * the CPU that had taken it was resumed here a second time, on the
     * stack it was using there. What is left is a task that never went on a
     * list, one that is ending here, and one that spins.
     */
    if ((!newtask) && (task) && (task->tc_State != TS_WAIT) && (task->tc_State != TS_READY) &&
        (task->tc_State != TS_INVALID) && (task->tc_State != TS_FROZEN) &&
        (!GetIntETask(task) || (GetIntETask(task)->iet_CpuNumber == cpunum)))
    {
        if (task->tc_State == TS_SPIN)
        {
            /* It has nothing to wait for but the lock: let it try again */
            KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL,
                        SPINLOCK_MODE_WRITE);
            KrnSpinLock(&PrivExecBase(SysBase)->TaskSpinningLock, NULL,
                        SPINLOCK_MODE_WRITE);
            if (task->tc_State == TS_SPIN)
            {
                Remove(&task->tc_Node);
                task->tc_State = TS_RUN;
                SET_THIS_TASK_LOCKED(task);
                fromReady = TRUE;
            }
            else
            {
                /* Another CPU has sent it on in the meantime */
                task = NULL;
            }
            KrnSpinUnLock(&PrivExecBase(SysBase)->TaskSpinningLock);
            KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);
        }
        newtask = task;
    }

    if (newtask != NULL)
    {
        BOOL launchtask = FALSE;

        if (fromReady)
        {
            DSCHED(bug("[Kernel:%02d] Preparing to run '%s' @ 0x%p\n",
                cpunum, newtask->tc_Node.ln_Name, newtask));

            SysBase->DispCount++;
            IDNESTCOUNT_SET(newtask->tc_IDNestCnt);
            if (GetIntETask(newtask))
                __atomic_fetch_and(&GetIntETask(newtask)->iet_FreezeFlags, (UBYTE)~IETF_WOKEN, __ATOMIC_RELEASE);
            if ((cpunum < 32) && CORE_SCHEDULER_TIME_AVAILABLE())
                core_dispatched_us[cpunum] = CORE_SCHEDULER_TIME_US();
            /* Only a fresh slice when the task changes or used its own,
             * or a fast-dispatching core never expires a quantum. */
            {
                struct IntETask *iet = GetIntETask(newtask);
                ULONG left = iet ? iet->iet_QuantumLeft : 0;

                SCHEDELAPSED_SET(left ? left : SCHEDQUANTUM_GET);
            }
            FLAG_SCHEDQUANTUM_CLEAR;
        }

        if (newtask->tc_State == TS_RUN)
        {
            /*
             * Check the stack of the task we are about to launch. A task
             * that fails is this CPU's running task by now; core_Switch(),
             * called below, makes the same test and puts it to wait.
             */
            if ((newtask->tc_SPReg > newtask->tc_SPLower) &&
                (newtask->tc_SPReg <= newtask->tc_SPUpper))
                launchtask = TRUE;
        }
        else if ((newtask->tc_State == TS_TOMBSTONED) || (newtask->tc_State == TS_REMOVED))
        {
            /* A task on its way out finishes on this CPU */
            launchtask = TRUE;
        }

        if (!launchtask)
        {
            /* if the new task shouldn't run - force a reschedule */
            DSCHED(bug("[Kernel:%02d] Skipping '%s' @ 0x%p (state %08x)\n", cpunum, newtask->tc_Node.ln_Name, newtask, newtask->tc_State));

            core_Switch();
            newtask = core_Dispatch();
        }
        else
        {
            DSCHED(bug("[Kernel:%02d] Launching '%s' @ 0x%p (state %08x)\n", cpunum, newtask->tc_Node.ln_Name, newtask, newtask->tc_State));
        }
    }
    else
    {
        /* Go idle if there is nothing to do */
        DSCHED(bug("[Kernel:%02d] No ready Task(s) - entering sleep mode\n", cpunum));

        /*
         * Idle counter is incremented every time when we enter here,
         * not only once. This is correct.
         */
        core_Trace(STALL_IDLE, NULL, 0, 0);
        SysBase->IdleCount++;
        FLAG_SCHEDSWITCH_SET;
    }

    EXEC_IRQFIQ_RESTORE(__if);

    return newtask;
}

/* Position of a run list lock in the order they are taken in; -1 for none */
static inline int core_TaskListOrder(ULONG state)
{
    switch (state)
    {
        case TS_RUN:
            return 0;
        case TS_READY:
            return 1;
        case TS_WAIT:
        case TS_FROZEN:
            return 2;
        case TS_SPIN:
            return 3;
        default:
            return -1;
    }
}

#if defined(TS_THAW)
/*
 * FreezeTasks() and its relatives (rom/exec/freeze_smp.c). A frozen task is
 * TS_FROZEN on the wait list, and iet_FrozenState says where it goes when it
 * is thawed. Freezing is rare and touches tasks in every state, so all three
 * locks are taken, in their order, and the lists are then at rest.
 *
 * A task that runs on another CPU cannot be moved from here: it is marked,
 * and core_Switch() freezes it when its CPU next switches it away. Exec
 * asks that CPU to reschedule and looks again.
 */
static inline struct IntETask *core_FreezeCandidate(struct Task *task, struct Task *all)
{
    struct IntETask *iet;

    if (!(task->tc_Flags & TF_ETASK) || !(iet = GetIntETask(task)))
        return NULL;
    /* Every task but the caller and the ones that asked to be left alone */
    if (all && ((task == all) ||
        (__atomic_load_n(&iet->iet_FreezeFlags, __ATOMIC_ACQUIRE) & IETF_FREEZE_EXEMPT)))
        return NULL;
    return iet;
}

static void core_FreezeLocked(struct Task *task, struct Task *all)
{
    struct IntETask *iet = core_FreezeCandidate(task, all);

    if (!iet)
        return;

    switch (task->tc_State)
    {
        case TS_READY:
            Remove(&task->tc_Node);
            core_Trace(STALL_CANCEL, task, TS_FROZEN, 0);
            iet->iet_FrozenState = TS_READY;
            __atomic_store_n(&task->tc_State, TS_FROZEN, __ATOMIC_SEQ_CST);
            Enqueue(&SysBase->TaskWait, &task->tc_Node);
            break;
        case TS_WAIT:
            /* It stays where it is, with a state Signal() leaves alone */
            iet->iet_FrozenState = TS_WAIT;
            __atomic_store_n(&task->tc_State, TS_FROZEN, __ATOMIC_SEQ_CST);
            break;
        case TS_RUN:
            if (task != GET_THIS_TASK)
                __atomic_fetch_or(&iet->iet_FreezeFlags, IETF_FREEZE_PENDING, __ATOMIC_ACQ_REL);
            break;
        default:
            break;
    }
}

static void core_ThawLocked(struct Task *task)
{
    struct IntETask *iet;

    if (!(task->tc_Flags & TF_ETASK) || !(iet = GetIntETask(task)))
        return;

    __atomic_fetch_and(&iet->iet_FreezeFlags, (UBYTE)~IETF_FREEZE_PENDING, __ATOMIC_ACQ_REL);

    if (task->tc_State != TS_FROZEN)
        return;

    if (iet->iet_FrozenState == TS_WAIT)
    {
        /*
         * Back to its wait. Signal() records its bits and then reads the
         * state, so the state is published first and the bits read after:
         * one of the two sees the other.
         */
        __atomic_store_n(&task->tc_State, TS_WAIT, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!(__atomic_load_n(&task->tc_SigRecvd, __ATOMIC_SEQ_CST) & (task->tc_SigWait | task->tc_SigExcept)))
            return;
    }

    /* It was ready, or what it waited for came while it was frozen */
    Remove(&task->tc_Node);
    task->tc_State = TS_READY;
    Enqueue(&SysBase->TaskReady, &task->tc_Node);
}

/* task == NULL: every task (but the caller and the exempt ones, to freeze) */
static void core_FreezeThaw(struct Task *task, BOOL freeze)
{
    struct Task *self = GET_THIS_TASK;
    struct Task *t, *next;
    unsigned int __if = EXEC_IRQFIQ_DISABLE();

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_WRITE);
    KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL, SPINLOCK_MODE_WRITE);
    KrnSpinLock(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL, SPINLOCK_MODE_WRITE);

    if (task)
    {
        if (freeze)
            core_FreezeLocked(task, NULL);
        else
            core_ThawLocked(task);
    }
    else if (freeze)
    {
        /* The wait list first: what comes off the ready list is added to it */
        ForeachNode(&SysBase->TaskWait, t)
            core_FreezeLocked(t, self);
        ForeachNodeSafe(&SysBase->TaskReady, t, next)
            core_FreezeLocked(t, self);
        ForeachNode(&PrivExecBase(SysBase)->TaskRunning, t)
            core_FreezeLocked(t, self);
    }
    else
    {
        ForeachNodeSafe(&SysBase->TaskWait, t, next)
            core_ThawLocked(t);
        ForeachNode(&PrivExecBase(SysBase)->TaskRunning, t)
            core_ThawLocked(t);
        /* A task marked while it ran may wait for a lock by now */
        KrnSpinLock(&PrivExecBase(SysBase)->TaskSpinningLock, NULL, SPINLOCK_MODE_READ);
        ForeachNode(&PrivExecBase(SysBase)->TaskSpinning, t)
            core_ThawLocked(t);
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskSpinningLock);
    }

    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskWaitSpinLock);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);

    EXEC_IRQFIQ_RESTORE(__if);
}
#endif /* TS_THAW */

/*
 * krnSysCallReschedTask(): move task to the list for newState.
 *
 * This runs in kernel context with interrupts off, which is where the run
 * lists are changed. A task's state and the list it is on change together,
 * under the locks of both lists, taken in the order TaskRunning, TaskReady,
 * TaskWait, TaskSpinning. The state says which list the task is on, and it
 * can change until that list's lock is held; so the locks are taken and the
 * state read again, and if it is not what it was they are dropped and the
 * whole test made again. Another CPU may have woken the task in the
 * meantime, and then there is nothing left to do.
 */
void core_ReschedTask(struct Task *task, ULONG newState)
{
    spinlock_t *fromLock, *toLock, *first, *second;
    struct List *toList;
    ULONG oldState;
    BOOL unspin = FALSE;
    unsigned int __if;
#ifdef CORE_SCHEDULER_WAKE_TARGET
    /* An idle CPU to tell about the woken task, or -1 */
    int kick = -1;
#endif

#if defined(TS_THAW)
    if ((newState == TS_FROZEN) || (newState == TS_THAW))
    {
        core_FreezeThaw(task, newState == TS_FROZEN);
        return;
    }
#endif

    if (newState == TS_UNSPIN)
    {
        newState = TS_READY;
        unspin = TRUE;
    }

    switch (newState)
    {
        case TS_READY:
            toLock = &PrivExecBase(SysBase)->TaskReadySpinLock;
            toList = &SysBase->TaskReady;
            break;
        case TS_SPIN:
            toLock = &PrivExecBase(SysBase)->TaskSpinningLock;
            toList = &PrivExecBase(SysBase)->TaskSpinning;
            break;
        case TS_REMOVED:
            toLock = NULL;
            toList = NULL;
            break;
        default:
            CORE_SCHEDULER_BUG("[Kernel] %s: unexpected state %u for task 0x%p, ignored\n",
                __func__, (unsigned)newState, task);
            return;
    }

    __if = EXEC_IRQFIQ_DISABLE();

    for (;;)
    {
        BOOL move = FALSE;

        oldState = task->tc_State;

        if (newState == TS_READY)
        {
            /* Only a waiting, spinning or new task is made ready. */
            move = (oldState == TS_WAIT) || (oldState == TS_INVALID) || (oldState == TS_ADDED) ||
                   (unspin && (oldState == TS_SPIN));
        }
        else if (newState == TS_SPIN)
        {
            /* Only a running task goes to the spinning list */
            move = (oldState == TS_RUN);
        }
        else
        {
            /* Not one that is on its way out already, and on no list */
            move = (oldState != TS_REMOVED) && (oldState != TS_TOMBSTONED);
        }

        if (!move)
        {
            EXEC_IRQFIQ_RESTORE(__if);
            return;
        }

        fromLock = core_TaskListSpinLock(oldState);

        /* Both locks, in their order */
        first = fromLock;
        second = toLock;
        if (fromLock && toLock && (core_TaskListOrder(newState) < core_TaskListOrder(oldState)))
        {
            first = toLock;
            second = fromLock;
        }
        if (first == second)
            second = NULL;

        if (first)
            KrnSpinLock(first, NULL, SPINLOCK_MODE_WRITE);
        if (second)
            KrnSpinLock(second, NULL, SPINLOCK_MODE_WRITE);

        /*
         * A task on no list (a new one) is known to its creator alone.
         * Otherwise it is on the list its state names, and stays there
         * while that list's lock is held.
         */
        if (!fromLock || (task->tc_State == oldState))
            break;

        if (second)
            KrnSpinUnLock(second);
        if (first)
            KrnSpinUnLock(first);
    }

    if (!toList && (newState == TS_REMOVED) && (oldState == TS_RUN) &&
        (task != GET_THIS_TASK) && GetIntETask(task))
    {
        /*
         * It is running on another CPU, and only that CPU can take it off
         * itself. It stays on TaskRunning, marked: the CPU drops it the
         * next time it is about to return to it (core_EvictTask(),
         * rom/kernel/kernel_intr.c), and then makes it TS_INVALID.
         * RemTask() asks that CPU to reschedule and waits for that.
         */
        GetIntETask(task)->iet_Evict = TRUE;
        __atomic_store_n(&task->tc_State, TS_REMOVED, __ATOMIC_RELEASE);

        if (second)
            KrnSpinUnLock(second);
        if (first)
            KrnSpinUnLock(first);

        EXEC_IRQFIQ_RESTORE(__if);
        return;
    }

    if (fromLock)
        Remove(&task->tc_Node);

    if (toList)
    {
        task->tc_State = newState;
        /* A task that waited runs before the ready ones of its priority */
        if ((newState == TS_READY) && (oldState == TS_WAIT))
        {
            core_EnqueueWoken(task);
#ifdef CORE_SCHEDULER_WAKE_TARGET
            /* Chosen under the lock: once the lock is dropped the task may
             * run, and end, on another CPU. */
            kick = CORE_SCHEDULER_WAKE_TARGET(task);
            if (kick >= 0)
                core_Trace(STALL_OFFER, task, kick, 0);
#endif
        }
        else
            Enqueue(toList, &task->tc_Node);
    }
    else
    {
        if (oldState == TS_READY)
            core_Trace(STALL_CANCEL, task, TS_REMOVED, 0);
        /* TS_REMOVED: on no list from here */
        task->tc_State = TS_TOMBSTONED;
    }

    if (second)
        KrnSpinUnLock(second);
    if (first)
        KrnSpinUnLock(first);

#ifdef CORE_SCHEDULER_WAKE_TARGET
    if (kick >= 0)
        CORE_SCHEDULER_KICK(kick);
#endif

    EXEC_IRQFIQ_RESTORE(__if);
}

/*
 * What exec calls for krnSysCallReschedTask() and krnSysCallSwitch(). The
 * run lists are changed in kernel context only, so a task gets there with
 * a system call. A caller that is in kernel context already, the IPI hook
 * that carries out a Signal() for instance, makes the move directly.
 */
void core_SysCallReschedTask(struct Task *task, ULONG state)
{
    if (AROS_SLIB_ENTRY(KrnIsSuper, Kernel, 13)())
        core_ReschedTask(task, state);
    else
        krnSysCall2(SC_RESCHEDTASK, task, state);
}

/* RemTask() removing the calling task: switch it away, do not dispatch */
void core_SysCallRemSwitch(void)
{
    krnSysCall(SC_REMSWITCH);
}

#else /* !__AROSEXEC_SMP__ */

/* Check if the currently running task on this cpu should be rescheduled */
BOOL core_Schedule(void)
{
#if defined(DEBUG)
    int cpunum = GetCPUNumber();
    (void)cpunum;
#endif
    struct Task *task = GET_THIS_TASK;
    BOOL corereschedule = TRUE;

    DSCHED(bug("[Kernel:%02d] core_Schedule()\n", cpunum));

    FLAG_SCHEDSWITCH_CLEAR;

    /* If task has pending exception, reschedule it so that the dispatcher may handle the exception */
    if (!(task->tc_Flags & TF_EXCEPT))
    {
        /* Is the TaskReady empty? If yes, then the running task is the only one. Let it work */
        if (IsListEmpty(&SysBase->TaskReady))
            corereschedule = FALSE;
        else
        {
            struct Task *nexttask;
            /*
                    If there are tasks ready for this cpu that have equal or lower priority,
                    and the current task has used its alloted time - reschedule so they can run
                */
            for (nexttask = (struct Task *)GetHead(&SysBase->TaskReady); nexttask != NULL; nexttask = (struct Task *)GetSucc(nexttask))
            {
                if (nexttask->tc_Node.ln_Pri <= task->tc_Node.ln_Pri)
                {
                    /* If the running task did not used it's whole quantum yet, let it work */
                    if (!FLAG_SCHEDQUANTUM_ISSET)
                        corereschedule = FALSE;
                }
                break;
            }
        }
    }

    DSCHED
        (
            if (corereschedule)
                CORE_SCHEDULER_BUG("[Kernel:%02d] '%s' @ 0x%p needs rescheduled ..\n", cpunum, task->tc_Node.ln_Name, task);
        )

    return corereschedule;
}

/* Switch the currently running task on this cpu to ready state */
void core_Switch(void)
{
#if defined(DEBUG)
    int cpunum = GetCPUNumber();
#endif
    struct Task *task = GET_THIS_TASK;

    DSCHED(bug("[Kernel:%02d] core_Switch(%08x)\n", cpunum, task->tc_State));

    /* Every outgoing task, not only TS_RUN: Wait() switches away in
     * TS_WAIT holding a Disable() level. */
    task->tc_IDNestCnt = IDNESTCOUNT_GET;

    /* Carry the unused slice with the task, or a task preempted more
     * often than the heartbeat ticks never expires its quantum. */
    if (GetIntETask(task))
        GetIntETask(task)->iet_QuantumLeft = SCHEDELAPSED_GET;

    if (task->tc_State == TS_RUN)
    {
        DSCHED(bug("[Kernel:%02d] Switching away from '%s' @ 0x%p\n", cpunum, task->tc_Node.ln_Name, task));
        task->tc_State = TS_READY;

        /* if the current task has gone out of stack bounds, suspend it to prevent further damage to the system */
        if (task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper)
        {
            CORE_SCHEDULER_BUG("[Kernel:%02d] '%s' @ 0x%p went out of stack limits\n", cpunum, task->tc_Node.ln_Name, task);
            CORE_SCHEDULER_BUG("[Kernel:%02d]  - Lower 0x%p, upper 0x%p, SP 0x%p\n", cpunum, task->tc_SPLower, task->tc_SPUpper, task->tc_SPReg);

            task->tc_SigWait    = 0;
            task->tc_State      = TS_WAIT;
            Enqueue(&SysBase->TaskWait, &task->tc_Node);

            Alert(AN_StackProbe);
        }

        if (task->tc_Flags & TF_SWITCH)
            AROS_UFC1NR(void, task->tc_Switch, AROS_UFCA(struct ExecBase *, SysBase, A6));

        if (task->tc_State == TS_READY)
        {
            DSCHED(bug("[Kernel:%02d] Setting '%s' @ 0x%p as ready\n", cpunum, task->tc_Node.ln_Name, task));
            Enqueue(&SysBase->TaskReady, &task->tc_Node);
        }
    }
}

/* Dispatch a "new" ready task on this cpu */
struct Task *core_Dispatch(void)
{
    struct Task *newtask;
    struct Task *task = GET_THIS_TASK;
#if defined(DEBUG)
    int cpunum = GetCPUNumber();
    (void)cpunum;
#endif

    DSCHED(bug("[Kernel:%02d] core_Dispatch()\n", cpunum));

    for (newtask = (struct Task *)GetHead(&SysBase->TaskReady); newtask != NULL; newtask = (struct Task *)GetSucc(newtask))
    {
        Remove(&newtask->tc_Node);
        break;
    }

    if ((!newtask) && (task) && (task->tc_State != TS_WAIT))
        newtask = task;

    if (newtask != NULL)
    {
        if (newtask->tc_State == TS_READY || newtask->tc_State == TS_RUN)
        {
            DSCHED(bug("[Kernel:%02d] Preparing to run '%s' @ 0x%p\n",
                cpunum, newtask->tc_Node.ln_Name, newtask));

            SysBase->DispCount++;
            IDNESTCOUNT_SET(newtask->tc_IDNestCnt);
            SET_THIS_TASK(newtask);
            /* Only a fresh slice when the task changes or used its own,
             * or a fast-dispatching core never expires a quantum. */
            {
                struct IntETask *iet = GetIntETask(newtask);
                ULONG left = iet ? iet->iet_QuantumLeft : 0;

                SCHEDELAPSED_SET(left ? left : SCHEDQUANTUM_GET);
            }
            FLAG_SCHEDQUANTUM_CLEAR;

            /* Check the stack of the task we are about to launch. */
            if ((newtask->tc_SPReg <= newtask->tc_SPLower) ||
                (newtask->tc_SPReg > newtask->tc_SPUpper))
                newtask->tc_State     = TS_WAIT;
            else
                newtask->tc_State     = TS_RUN;
        }

        BOOL launchtask = TRUE;
        if (newtask->tc_State == TS_WAIT)
        {
            Enqueue(&SysBase->TaskWait, &newtask->tc_Node);
            launchtask = FALSE;
        }

        if (!launchtask)
        {
            /* if the new task shouldn't run - force a reschedule */
            DSCHED(bug("[Kernel:%02d] Skipping '%s' @ 0x%p (state %08x)\n", cpunum, newtask->tc_Node.ln_Name, newtask, newtask->tc_State));

            core_Switch();
            newtask = core_Dispatch();
        }
        else
        {
            DSCHED(bug("[Kernel:%02d] Launching '%s' @ 0x%p (state %08x)\n", cpunum, newtask->tc_Node.ln_Name, newtask, newtask->tc_State));
        }
    }
    else
    {
        /* Go idle if there is nothing to do */
        DSCHED(bug("[Kernel:%02d] No ready Task(s) - entering sleep mode\n", cpunum));

        /*
         * Idle counter is incremented every time when we enter here,
         * not only once. This is correct.
         */
        SysBase->IdleCount++;
        FLAG_SCHEDSWITCH_SET;
    }

    return newtask;
}

#endif /* __AROSEXEC_SMP__ */

/*
 * Usage = growth of iet_private2 (cumulative busy us, kept by cpu_Switch)
 * over the window, scaled to 0..0xffffffff. The field is not reset -
 * KATTR_CPULoad reads it too - so keep the previous sample per task.
 * 32-bit maths throughout, for the counter's ~71 minute wrap.
 */
static void core_TaskUsageWindow(struct Task *t, ULONG now)
{
    struct IntETask *iet;
    ULONG busyNow, window;

    if (!(t->tc_Flags & TF_ETASK) || !t->tc_UnionETask.tc_ETask)
        return;

    iet = IntETask(t->tc_UnionETask.tc_ETask);
    busyNow = (ULONG)iet->iet_private2;

    /* A running task has not committed its current slice yet.
     * iet_private1 == 0 means never dispatched. */
    if ((t->tc_State == TS_RUN) && iet->iet_private1)
        busyNow += now - (ULONG)iet->iet_private1;

    window = now - (ULONG)iet->iet_LastUsageStamp;

    if (iet->iet_LastUsageStamp && window)
    {
        ULONG busy = busyNow - (ULONG)iet->iet_LastBusy;

        if (busy >= window)
            iet->iet_CpuUsage = 0xffffffff;
        else
            iet->iet_CpuUsage = (ULONG)(((UQUAD)busy << 32) / window);
    }
    else
        iet->iet_CpuUsage = 0;      /* first sample */

    iet->iet_LastBusy = busyNow;
    iet->iet_LastUsageStamp = now;
}

/*
 * Refresh iet_CpuUsage for TaskTag_CPUUsage. Driven from the VBlank IRQ,
 * not the per-core CNTP heartbeat: that is an FIQ, and the list locks
 * below are also taken by the IPI handler in FIQ context.
 */
void core_TaskCPUUsage(void)
{
    struct Task *t;
    ULONG now;
#if defined(__AROSEXEC_SMP__)
    unsigned int __if;
#endif

    if (!SysBase || !CORE_SCHEDULER_TIME_AVAILABLE())
        return;

    now = (ULONG)CORE_SCHEDULER_TIME_US();
    if (core_TaskUsageStamp && ((now - core_TaskUsageStamp) < TASKUSAGE_WINDOW))
        return;
    core_TaskUsageStamp = now;

#if defined(__AROSEXEC_SMP__)
    __if = EXEC_IRQFIQ_DISABLE();

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&PrivExecBase(SysBase)->TaskRunning, t)
        core_TaskUsageWindow(t, now);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);

    KrnSpinLock(&PrivExecBase(SysBase)->TaskSpinningLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&PrivExecBase(SysBase)->TaskSpinning, t)
        core_TaskUsageWindow(t, now);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskSpinningLock);

    KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL, SPINLOCK_MODE_READ);
#else
    t = GET_THIS_TASK;
    if (t)
        core_TaskUsageWindow(t, now);
#endif
    ForeachNode(&SysBase->TaskReady, t)
        core_TaskUsageWindow(t, now);
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);

    KrnSpinLock(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL, SPINLOCK_MODE_READ);
#endif
    ForeachNode(&SysBase->TaskWait, t)
        core_TaskUsageWindow(t, now);
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskWaitSpinLock);

    EXEC_IRQFIQ_RESTORE(__if);
#endif
}
