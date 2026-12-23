/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    Desc: Send some signal to a given task
*/

#define DEBUG 0
#include <aros/debug.h>

#include <exec/execbase.h>
#include <aros/libcall.h>
#include <proto/exec.h>

#define __AROS_KERNEL__
#include "exec_intern.h"

#if defined(__AROSEXEC_SMP__)
#include <aros/atomic.h>
#include <utility/hooks.h>

#include "etask.h"
#include "kernel_ipi.h"
#include <exec/processmessage.h>
#include <dos/dosextens.h>
#include "exec_util.h"
#include <hardware/intbits.h>
#include "chipset.h"

/*
 * A task of higher priority than the running one became ready: have the
 * scheduler look again. Unlike Reschedule(), which is a task giving up the
 * CPU, this leaves the running task its quantum.
 */
static void signal_Preempt(struct ExecBase *SysBase)
{
    struct KernelBase *KernelBase = __kernelBase;
    BOOL switchpending = FLAG_SCHEDSWITCH_ISSET;

    (void)SysBase;
    FLAG_SCHEDSWITCH_SET;
    if (TDNESTCOUNT_GET < 0)
    {
        if (IDNESTCOUNT_GET < 0)
            KrnSchedule();
        else if (!switchpending)
            CUSTOM_CAUSE(INTF_SOFTINT);
    }
}

/* A platform whose CPUs can stop says which ones still run. */
#ifndef EXEC_CPU_ONLINE
#define EXEC_CPU_ONLINE(cpu) 1
#endif

/*
 * The tasks each CPU is waking at this moment.
 *
 * From the moment a task has its signal, or its message, it can run on
 * another CPU, finish and be freed. The CPU that woke it still has to look
 * at it: at its state, at the CPU it runs on, and at whether it is about to
 * wait. So that CPU notes the task here first, and RemTask() waits until
 * the note is gone before anything of the task is freed.
 *
 * No barrier is needed on this side. The note is written before the bits
 * are set, or before the port is unlocked, and both are releases; the task
 * takes its signal or its message with an acquire, so when it comes to
 * RemTask() it sees the note.
 *
 * One CPU can wake several at once: PutMsg() notes the task before it calls
 * Signal(), and a Signal() that waits for a free entry to send its call in
 * carries out the calls that others have sent here meanwhile.
 */
#define WAKE_CPUS       256
#define WAKE_HELD       8
static struct
{
    struct Task *held[WAKE_HELD];
} __attribute__((aligned(128))) signal_Waking[WAKE_CPUS];

struct Task **Exec_WakeBegin(struct Task *task, struct ExecBase *SysBase)
{
    struct KernelBase *KernelBase = __kernelBase;
    struct Task **held = signal_Waking[KrnGetCPUNumber()].held;
    int i;

    (void)SysBase;
    for (i = 0; i < WAKE_HELD; i++)
    {
        if (__atomic_load_n(&held[i], __ATOMIC_RELAXED) == NULL)
        {
            __atomic_store_n(&held[i], task, __ATOMIC_RELAXED);
            return &held[i];
        }
    }
    return NULL;
}

void Exec_WakeEnd(struct Task **held)
{
    if (held != NULL)
        __atomic_store_n(held, NULL, __ATOMIC_RELEASE);
}

/* Looks at a note before it is taken to be a dead one, about a second */
#define WAKE_PATIENCE   0x10000000

/*
 * Called from RemTask() once the task is terminal. Whoever is waking it has
 * its interrupts off and is done in a moment. Two never are, and touch
 * nothing any more: a CPU that halted in the middle of it, and a task that
 * crashed there, whose note this removes.
 */
void Exec_WaitWakers(struct Task *task, struct ExecBase *SysBase)
{
    struct KernelBase *KernelBase = __kernelBase;
    int cpu, i, count = KrnGetCPUCount();

    (void)SysBase;
    for (cpu = 0; (cpu < count) && (cpu < WAKE_CPUS); cpu++)
    {
        for (i = 0; i < WAKE_HELD; i++)
        {
            struct Task **held = &signal_Waking[cpu].held[i];
            ULONG looks = 0;

            while ((__atomic_load_n(held, __ATOMIC_ACQUIRE) == task) && EXEC_CPU_ONLINE(cpu))
            {
                if (++looks == WAKE_PATIENCE)
                {
                    struct Task *dead = task;

                    if (__atomic_compare_exchange_n(held, &dead, NULL, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                        bug("[Exec] CPU %d never finished waking task %p\n", cpu, task);
                    break;
                }
            }
        }
    }
}

/*
 * A task belongs to one CPU at a time, and its state is changed on that
 * CPU. A Signal() for a task that is running on another CPU, or that this
 * CPU may not run, is not carried out here: it is sent to a CPU that owns
 * the task and carried out there, by this hook.
 */
AROS_UFH3(IPTR, signal_hook,
    AROS_UFHA(struct IPIHook *, hook, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1)
)
{
    AROS_USERFUNC_INIT

    struct ExecBase *SysBase = (struct ExecBase *)hook->ih_Args[0];
    struct Task *target = (struct Task *)hook->ih_Args[1];
    ULONG sigset = (ULONG)hook->ih_Args[2];

    D(
        struct KernelBase *KernelBase = __kernelBase;
        int cpunum = KrnGetCPUNumber();
        bug("[Exec] CPU%03d: Using IPI to do Signal(%p, %08x), SysBase=%p\n", cpunum, target, sigset, SysBase);
    );

    Signal(target, sigset);

    return 0;

    AROS_USERFUNC_EXIT
}

/*
 * A task that runs on another CPU and is not in Wait() has nothing sent to
 * it. Its bits are set, and it tests them before it can wait: Wait() says
 * that it is about to (iet_WaitArmed) and then reads the bits, Signal() sets
 * the bits and then reads that, with a full barrier in between on both
 * sides, so one of the two sees the other. A call sent to such a task only
 * interrupts it, and a task that many requests reach while it works spends
 * its time in the handler. Exception bits are raised on the task's CPU, so
 * those are sent.
 */
static inline BOOL signal_TargetBusy(struct Task *task)
{
    struct IntETask *iet = IntETask(task->tc_UnionETask.tc_ETask);

    return !__atomic_load_n(&iet->iet_WaitArmed, __ATOMIC_SEQ_CST) &&
           !(task->tc_SigRecvd & task->tc_SigExcept);
}

/*
 * A running CPU that may run the task, -1 without one. A call sent to a
 * stopped CPU is never carried out: the task would keep its signal and
 * never be woken, and with it whoever waits for that task.
 */
static int signal_AffinityCPU(struct IntETask *iet, struct ExecBase *SysBase)
{
    struct KernelBase *KernelBase = __kernelBase;
    int cpu, count = KrnGetCPUCount();

    (void)SysBase;
    for (cpu = 0; cpu < count; cpu++)
    {
        if (EXEC_CPU_ONLINE(cpu) && KrnCPUInMask(cpu, iet->iet_CpuAffinity))
            return cpu;
    }
    return -1;
}

/*
 * Have a CPU that owns the task carry the Signal() out. The bits are in the
 * task already: the call that goes there adds none, it makes the test for
 * waking the task on the CPU that can tell. FALSE if that CPU turns out to
 * be this one, and the caller has to carry it out.
 */
static BOOL signal_Forward(struct Task *task, ULONG state, int cpunum, struct ExecBase *SysBase)
{
    struct KernelBase *KernelBase = __kernelBase;
    struct IntETask *iet = IntETask(task->tc_UnionETask.tc_ETask);
    struct Hook h;
    IPTR args[3];
    // We cannot use KrnAllocCPUMask() since this function uses AllocMem
    // And we cannot use AllocMem from interrupts (where Signal() is allowed)...
    ULONG mask[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }; // CPU mask large enough for 256 CPUs...
    void *cpu_mask = &mask;
    int targetcpu = 0;

    args[0] = (IPTR)SysBase;
    args[1] = (IPTR)task;
    args[2] = 0;

    /* Task is running *now* on another CPU, send signal there */
    if (state == TS_RUN)
    {
        targetcpu = iet->iet_CpuNumber;
    }
    else
    {
        targetcpu = signal_AffinityCPU(iet, SysBase);
        if (targetcpu < 0)
            return FALSE;
#ifdef EXEC_WAKE_ROUTE
        /* Only the remote check for an ordinary waiter can move. A running
         * task belongs to its owner, and exceptions keep their usual path. */
        if (state == TS_WAIT && !(task->tc_SigRecvd & task->tc_SigExcept) &&
            (task->tc_SigRecvd & task->tc_SigWait))
        {
            int cpu = EXEC_WAKE_ROUTE(targetcpu, iet);
            if (cpu != targetcpu && cpu >= 0 && cpu < KrnGetCPUCount() &&
                EXEC_CPU_ONLINE(cpu) && KrnCPUInMask(cpu, iet->iet_CpuAffinity))
                targetcpu = cpu;
        }
#endif
    }

    if (targetcpu == cpunum)
        return FALSE;

    D(bug("[Exec] %s: Signaling CPU%03d using IPI...\n", __func__, targetcpu));

    h.h_Entry = signal_hook;
    KrnGetCPUMask(targetcpu, cpu_mask);
    core_DoCallIPI(&h, cpu_mask, 1, 3, args, (void *)KernelBase);

    return TRUE;
}

/*
 * Called from RemTask() once the task is terminal, before its memory can
 * go away, so no CPU carries out a queued Signal() naming a freed task.
 */
void Exec_CancelSignalIPIs(struct Task *task, struct ExecBase *SysBase)
{
    core_CancelCallIPIs((APTR)signal_hook, (IPTR)task);
}

/*
 * TryProcessMessage() may not wait, and a Signal() for a task that another
 * CPU owns can: it sends a call there, and waits for an entry to send it
 * in when none is free. So the entry is reserved first, without waiting,
 * and the message goes into the port only once the call that wakes its
 * owner is certain to go.
 *
 * The wake-up is always a call, to this CPU as well: it runs Signal() when
 * the registry lock is no longer held, so nothing of the scheduler runs
 * under that lock.
 *
 * The registry is held for reading with interrupts off from the identity
 * test to the commit. RemTask() makes the identity invisible first, under
 * the same lock for writing, and only then makes the task terminal and
 * drops the calls queued for it: a call committed here is in the queue
 * before RemTask() looks for it.
 */
ULONG Exec_TryProcessMessage(struct Task *task, ULONG id,
    struct Message *message, ULONG signals, struct ExecBase *SysBase)
{
#if defined(KERNEL_IPI_TRY_CLAIM)
    struct KernelBase *KernelBase = __kernelBase;
    struct MsgPort *port;
    struct Hook hook;
    IPTR args[3];
    APTR claim;
    ULONG result, state;
    int cpu;

    result = Exec_LockProcessIdentity(task, id, SysBase);
    if (result != TPM_OK)
        return result;

    state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);
    if ((state == TS_INVALID) || (state == TS_REMOVED) || (state == TS_TOMBSTONED))
    {
        result = TPM_BUSY;
        goto done;
    }

    /* A query of the identity */
    if ((message == NULL) && (signals == 0))
        goto done;

    port = &((struct Process *)task)->pr_MsgPort;
    if (message != NULL)
    {
        if (((port->mp_Flags & PF_ACTION) != PA_SIGNAL) ||
            (port->mp_SigTask != task) || (port->mp_SigBit >= 32))
        {
            result = TPM_INVALID;
            goto done;
        }
        signals |= 1UL << port->mp_SigBit;
    }

    /*
     * The CPU that can tell whether the task has to be woken: the one it
     * runs on, or one that may run it. If the task has moved by the time
     * the call is run, Signal() sends it on from there.
     */
    cpu = KrnGetCPUNumber();
    if (PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity)
    {
        struct IntETask *iet = IntETask(task->tc_UnionETask.tc_ETask);

        if (state == TS_RUN)
            cpu = iet->iet_CpuNumber;
        else if (!KrnCPUInMask(cpu, iet->iet_CpuAffinity))
        {
            cpu = signal_AffinityCPU(iet, SysBase);
            if (cpu < 0)
            {
                result = TPM_BUSY;
                goto done;
            }
        }
    }

    claim = core_TryClaimCallIPI(cpu);
    if (claim == NULL)
    {
        result = TPM_BUSY;
        goto done;
    }

    /* Nothing can fail from here, and the message is the process's */
    if (message != NULL)
    {
        EXEC_SPINLOCK_LOCK(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
        AddTail(&port->mp_MsgList, &message->mn_Node);
        /* The type after the node is linked, as PutMsg() does */
        __atomic_store_n(&message->mn_Node.ln_Type, NT_MESSAGE, __ATOMIC_RELEASE);
        EXEC_SPINLOCK_UNLOCK(&port->mp_SpinLock);
    }

    hook.h_Entry = signal_hook;
    hook.h_SubEntry = NULL;
    hook.h_Data = NULL;
    args[0] = (IPTR)SysBase;
    args[1] = (IPTR)task;
    args[2] = (IPTR)signals;
    core_CommitCallIPI(claim, cpu, &hook, 3, args);

done:
    Exec_UnlockProcessIdentity(SysBase);
    return result;
#else
    /* This port has no call that fails instead of waiting */
    (void)task; (void)id; (void)message; (void)signals; (void)SysBase;
    return TPM_UNSUPPORTED;
#endif
}
#endif

/*****************************************************************************

    NAME */

#if defined(__mc68000)
void Exec_SignalSlow(struct Task *task, ULONG signalSet, struct ExecBase *SysBase)
#else
        AROS_LH2(void, Signal,

/*  SYNOPSIS */
        AROS_LHA(struct Task *,     task,      A1),
        AROS_LHA(ULONG,             signalSet, D0),

/*  LOCATION */
        struct ExecBase *, SysBase, 54, Exec)
#endif

/*  FUNCTION
        Send some signals to a given task. If the task is currently waiting
        on these signals, has a higher priority as the current one and if
        taskswitches are allowed the new task begins to run immediately.

    INPUTS
        task      - Pointer to task structure.
        signalSet - The set of signals to send to the task.

    RESULT

    NOTES
        This function may be used from interrupts.

    EXAMPLE

    BUGS

    SEE ALSO
        AllocSignal(), FreeSignal(), Wait(), SetSignal(), SetExcept()

    INTERNALS

    HISTORY

******************************************************************************/
{
#if !defined(__mc68000)
    AROS_LIBFUNC_INIT
#endif

    struct Task *thisTask = GET_THIS_TASK;
    ULONG state;

#if defined(__AROSEXEC_SMP__)
    struct KernelBase *KernelBase = __kernelBase;
    struct Task **held;
    ULONG pending;
    int cpunum;

    /*
     * Interrupts are off from here to the end. Everything below compares
     * the task's CPU with this one; a caller that could be moved to another
     * CPU in between would compare with the wrong one, send nothing, and
     * leave the task to wait with the signal set.
     */
    Disable();
    cpunum = KrnGetCPUNumber();

    /* The task is looked at until the end, and can be gone by then */
    held = WakeBegin(task);

    /*
        * # If current CPU number is not the task's CPU and the task is running now, send signal to that task
        *   from CPU which the task is running on.
        * # If task is not running and the current CPU is not in the Affinitymask, send signal to CPU form Affinity mask
        * # If task is not running and the current CPU is in the Affinity mask, just proceed with regular signal
    */
    /*
     * The scheduler writes the task's CPU number before it publishes
     * TS_RUN; the state is read first here, with acquire ordering, so the
     * number read after it is the right one.
     */
    state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);

    /*
     * A task that is being removed is on no run list and is not woken. Its
     * signal is recorded and nothing is sent after it: RemTask() drops the
     * calls queued for the task once it is in this state, and must not
     * find a new one behind its back.
     */
    if ((state == TS_REMOVED) || (state == TS_TOMBSTONED) || (state == TS_INVALID))
    {
        __AROS_ATOMIC_OR_L(task->tc_SigRecvd, signalSet);
        goto done;
    }

    /*
     * The signals are set here, before anything is sent to another CPU:
     * when Signal() returns the task has them, whichever CPU wakes it. A
     * call that reaches the task's CPU later sets nothing, so it cannot
     * bring back a signal the task has taken in the meantime.
     */
    pending = __atomic_fetch_or(&task->tc_SigRecvd, signalSet, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    if ((PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) &&
        (((state == TS_RUN) && (IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuNumber != cpunum)) ||
        !KrnCPUInMask(cpunum, IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuAffinity)))
    {
        /*
         * Signals are not counted. If every one of these is pending for
         * the task already, whoever set them has woken the task or is
         * about to, and the task cannot wait again without seeing them;
         * there is nothing to add, and nothing to send. Without this a
         * task that many CPUs signal keeps its own CPU in the IPI handler.
         *
         * Not for bits that raise an exception: one can be pending since
         * before it was made an exception bit (another task stores
         * tc_SigExcept and then signals the bit, as pthread does to park
         * a worker whose cancel signal it ignored), and then nobody has
         * raised it. Only the task's CPU can raise it, so it is sent.
         */
        if (signalSet && ((pending & signalSet) == signalSet) &&
            !(signalSet & task->tc_SigExcept))
        {
            goto done;
        }

        /* Running there, and not about to wait */
        if ((state == TS_RUN) && signal_TargetBusy(task))
        {
            goto done;
        }

        if (signal_Forward(task, state, cpunum, SysBase))
        {
            goto done;
        }
    }

    if (cpunum != 0)
    {
        D(bug("[Exec] %s(0x%p, %08lX) on CPU%03d\n", __func__, task, signalSet, cpunum));
    }
#else
    D(bug("[Exec] %s(0x%p, %08lX)\n", __func__, task, signalSet);)

    Disable();
#endif

    D(bug("[Exec] %s: Target signal flags : %08x ->", __func__, task->tc_SigRecvd);)
    /* Set the signals in the task structure. */
#if defined(__AROSEXEC_SMP__)
    /*
     * The state is read after the bits are set, and only once. The task
     * can have been taken off TaskReady and started on another CPU since
     * the test above. It then belongs to that CPU: it may be about to test
     * its signals and wait, and only that CPU can tell. Send the signal
     * there, as the test above does for a task that was already running.
     */
    state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);
    if ((state == TS_RUN) &&
        (PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) &&
        (IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuNumber != cpunum))
    {
        if (signal_TargetBusy(task))
        {
            goto done;
        }

        if (signal_Forward(task, state, cpunum, SysBase))
        {
            goto done;
        }
    }
#else
    task->tc_SigRecvd |= signalSet;
    state = task->tc_State;
#endif
    D(bug(" %08x\n", task->tc_SigRecvd);)

    /* Do those bits raise exceptions? */
    if (task->tc_SigRecvd & task->tc_SigExcept)
    {
        /* Yes. Set the exception flag. */
#if defined(__AROSEXEC_SMP__)
        __AROS_ATOMIC_OR_B(task->tc_Flags, TF_EXCEPT);
#else
        task->tc_Flags |= TF_EXCEPT;
#endif
        D(bug("[Exec] %s: TF_EXCEPT set\n", __func__);)

        /*
                if the target task is running (called from within interrupt handler, or from another processor),
                raise the exception or defer it for later.
            */
        if (state == TS_RUN)
        {
            D(bug("[Exec] %s: calling Reschedule to raise Exception for RUN Task\n", __func__);)
            /* Order a reschedule */
            Reschedule();
            goto done;
        }
    }

    /* Does the target task have signals to process ? */
    if (task->tc_SigRecvd & (task->tc_SigWait | task->tc_SigExcept))
    {
#if defined(__AROSEXEC_SMP__)
        if ((state == TS_WAIT) || (state == TS_READY))
        {
            /*
             * Once the task is READY another CPU can run it, and it can be
             * gone before we look again. Read what is needed first and do
             * not touch the task afterwards.
             */
            BYTE targetPri = task->tc_Node.ln_Pri;

            if (state == TS_WAIT)
            {
                D(bug("[Exec] %s: Signaling WAIT Task 0x%p\n", __func__, task);)
                /*
                 * Move it to the ready list. The move is made in kernel
                 * context under the list locks, and it looks at the state
                 * again there: if another CPU has woken the task already,
                 * nothing is done.
                 */
                krnSysCallReschedTask(task, TS_READY);
            }

            /*
             * Has it a higher priority than the running task? An idle CPU
             * has none, and looks at the ready list on its way out of the
             * interrupt that brought it here.
             */
            if (thisTask && (targetPri > thisTask->tc_Node.ln_Pri) && (thisTask->tc_State == TS_RUN))
            {
                D(bug("[Exec] %s: Task has higher priority ...\n", __func__);)
                /*
                    Yes. A taskswitch is necessary. Prepare one if possible.
                    (If the current task is not running it is already moved)
                    The running task keeps what is left of its quantum.
                */
                signal_Preempt(SysBase);
            }
            else if (thisTask && (targetPri == thisTask->tc_Node.ln_Pri) && (thisTask->tc_State == TS_RUN))
            {
                /*
                    An equal. The scheduler decides, by how long this task
                    has had the CPU, whether the woken one runs now; it is
                    asked when task switching is next allowed.
                */
                FLAG_SCHEDSWITCH_SET;
            }
        }
#else
        if (state == TS_WAIT)
        {
            D(
            bug("[Exec] %s: Signaling WAIT Task 0x%p '%s' pri %d\n", __func__, task, task->tc_Node.ln_Name, task->tc_Node.ln_Pri);
            )
            /* Yes. Move it to the ready list. */
            Remove(&task->tc_Node);
            task->tc_State = TS_READY;
            Enqueue(&SysBase->TaskReady, &task->tc_Node);
        }

        if (task->tc_State == TS_READY)
        {
            /* Has it a higher priority than the running task? */
            if (task->tc_Node.ln_Pri > thisTask->tc_Node.ln_Pri)
            {
                D(bug("[Exec] %s: Task has higher priority ...\n", __func__);)
                /*
                    Yes. A taskswitch is necessary. Prepare one if possible.
                    (If the current task is not running it is already moved)
                */
                if (thisTask->tc_State == TS_RUN)
                {
                    Reschedule();
                }
            }
            D(else bug("[Exec] %s: Letting Task process signal when next scheduled to run...\n", __func__);)
        }
#endif
    }

done:
#if defined(__AROSEXEC_SMP__)
    WakeEnd(held);
#endif
    Enable();

    D(
        bug("[Exec] %s: 0x%p finished signal processing\n", __func__, task);
    )

#if !defined(__mc68000)
    AROS_LIBFUNC_EXIT
#endif
}
