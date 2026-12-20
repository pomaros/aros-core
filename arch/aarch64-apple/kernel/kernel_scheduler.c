/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 *
 * The AArch64 scheduler with this platform's clock and console, the CPU a
 * saved context must resume on, and the parking of restricted threads.
 */
#include <aros/config.h>
#include "smp.h"
#include "restricted.h"
#include "task_tls.h"
#include "kernel_ipi.h"
#include "cpu_monitor.h"
#define CORE_SCHEDULER_BUG(...) _bug(NULL, __VA_ARGS__)
#if defined(__AROSEXEC_SMP__)
static int restricted_park(struct Task *, int);
#define CORE_SCHEDULER_PARK(task, commit) restricted_park(task, commit)
static int resume_cpu(struct Task *);
extern void AROSAppleReadTaskName(const char *, char *, uint32_t);
#define CORE_SCHEDULER_READ_NAME AROSAppleReadTaskName
#define CORE_SCHEDULER_RESUME_CPU(task) resume_cpu(task)
#define CORE_SCHEDULER_TIME_US() AROSAppleSMPTimeUS()
#define CORE_SCHEDULER_TRACE_CLOCK STALL_CLOCK_CNTVCT_US
#define CORE_SCHEDULER_TIME_AVAILABLE() 1
#else
/* Per-task CPU accounting needs the SMP timer. */
#define CORE_SCHEDULER_TIME_US() 0
#define CORE_SCHEDULER_TIME_AVAILABLE() 0
#endif
#include "../../aarch64-native/kernel/kernel_scheduler.c"
#if defined(__AROSEXEC_SMP__) && !defined(CORE_SCHEDULER_RESUME_CPU)
#error "SMP dispatch must honor the CPU recorded in a native saved context"
#endif

static struct ExceptionContext *restricted_context(struct Task *task)
{
    return task && (task->tc_Flags & TF_ETASK) && task->tc_UnionETask.tc_ETask ?
        task->tc_UnionETask.tc_ETask->et_RegFrame : NULL;
}
#if defined(__AROSEXEC_SMP__)
/* A ready task's context is complete: its CPU saved it before queueing it. */
static int resume_cpu(struct Task *task)
{
    struct ExceptionContext *context=restricted_context(task);
    return context ? AROSAppleTaskResumeCPU(context) : -1;
}
/*
 * A restricted thread is kept from running by its park reasons: its own
 * wait for its controller's reply, and its controller's suspension. They
 * live in the thread's execution record and are set and taken away under
 * the TaskRunning lock, nothing else.
 *
 * The scheduler asks here where it decides what becomes of a task. With
 * commit set it holds the TaskRunning lock and is about to put the task on
 * the wait list: PARKED then says that the thread's saved context is
 * complete and stays as it is until the last reason is gone. Without commit
 * (core_Schedule) the answer only decides whether to switch; the switch
 * asks again under the lock.
 */
static int restricted_park(struct Task *task, int commit)
{
    struct ExceptionContext *context=restricted_context(task);
    if (!context) return 0;
    struct AROSAppleTaskExecution *execution=AROSAppleTaskExecution(context);
    if (!(execution->park_flags&AROS_TASK_PARK_REASONS)) return 0;
    if (commit) {
        execution->park_flags|=AROS_TASK_PARKED;
        task->tc_SigWait=0;
    }
    return 1;
}
/*
 * Change a thread's park reasons, and put the thread where they say.
 *
 * Holding the TaskRunning lock, a thread's state is one of four:
 *
 * - running: only its CPU can take it off itself. A new suspension asks
 *   that CPU to reschedule; core_Switch() finds the reason under this same
 *   lock, which it holds from its test until the thread is on the wait
 *   list. Taking the last reason away needs nothing more for the same
 *   reason: the thread either has not been tested yet, or is waiting by
 *   the time this function has the lock.
 * - ready: nothing can dispatch it while the lock is held. With a reason
 *   it goes to the wait list at once, so its controller sees PARKED.
 * - waiting, parked: without a reason left it goes to the ready list.
 * - frozen (FreezeTasks): it stays; only where it thaws to changes.
 *
 * The lists are locked in the scheduler's order, after TaskRunning.
 */
static int restricted_park_control(struct Task *task,struct ExceptionContext *context,
    uint64_t set,uint64_t clear)
{
    struct ExecBase *base=SysBase;
    int ok=0;
    unsigned self,kick=AROS_APPLE_SMP_MAX_CPUS;
    if (!task || !context || ((set|clear)&~AROS_TASK_PARK_REASONS) || (set&clear)) return 0;
    unsigned int masks=EXEC_IRQFIQ_DISABLE();
    self=AROSCPUCurrentIndex();
    KrnSpinLock(&PrivExecBase(base)->TaskRunningSpinLock,NULL,SPINLOCK_MODE_WRITE);
    ULONG state=task->tc_State;
    if (restricted_context(task)!=context ||
        (state!=TS_RUN && state!=TS_READY && state!=TS_WAIT && state!=TS_FROZEN)) goto done;
    struct AROSAppleTaskExecution *execution=AROSAppleTaskExecution(context);
    if (!execution->root) goto done;
    /* Only the running payload can admit a wait. A controller may suspend
     * any active member, including a ready or already waiting context. */
    if ((set&AROS_TASK_PARK_WAIT) && (task!=GET_THIS_TASK || state!=TS_RUN)) goto done;
    uint64_t old=execution->park_flags;
    execution->park_flags=(old|set)&~clear;
    if (execution->park_flags&AROS_TASK_PARK_REASONS) {
        if (state==TS_READY) {
            KrnSpinLock(&PrivExecBase(base)->TaskReadySpinLock,NULL,SPINLOCK_MODE_WRITE);
            KrnSpinLock(&PrivExecBase(base)->TaskWaitSpinLock,NULL,SPINLOCK_MODE_WRITE);
            /* Still ready: a RemTask() takes the ready lock alone. */
            if (task->tc_State==TS_READY) {
                Remove(&task->tc_Node);
                core_Trace(STALL_CANCEL, task, TS_WAIT, 0);
                execution->park_flags|=AROS_TASK_PARKED;
                task->tc_SigWait=0;
                __atomic_store_n(&task->tc_State,TS_WAIT,__ATOMIC_SEQ_CST);
                Enqueue(&base->TaskWait,&task->tc_Node);
            }
            KrnSpinUnLock(&PrivExecBase(base)->TaskWaitSpinLock);
            KrnSpinUnLock(&PrivExecBase(base)->TaskReadySpinLock);
        } else if (state==TS_RUN && (set&AROS_TASK_PARK_SUSPEND)) {
            /* Its CPU saves and parks it; PARKED acknowledges. */
            kick=(unsigned)GetIntETask(task)->iet_CpuNumber;
        }
    } else {
        execution->park_flags=0;
        if ((old&AROS_TASK_PARKED) && state!=TS_RUN && state!=TS_READY) {
            KrnSpinLock(&PrivExecBase(base)->TaskReadySpinLock,NULL,SPINLOCK_MODE_WRITE);
            KrnSpinLock(&PrivExecBase(base)->TaskWaitSpinLock,NULL,SPINLOCK_MODE_WRITE);
            if (task->tc_State==TS_WAIT) {
                unsigned cpu;
                Remove(&task->tc_Node);
                task->tc_State=TS_READY;
                /* It waited: before the ready tasks of its priority */
                core_EnqueueWoken(task);
                /* An interrupt costs its target a forced switch and, in a
                 * virtual machine, several exits to the hypervisor, so it
                 * goes to one CPU that has a use for it: an idle one that
                 * may run the thread. With every such CPU busy the thread
                 * waits its turn on the ready list; this CPU looks at the
                 * list on its way out. */
                uint32_t online=AROSAppleSMPOnlineMask();
                kick=self;
                for (cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu)
                    if (cpu!=self && (online&(1U<<cpu)) && AROSCPUIdle(cpu) &&
                        core_AffinityMatch(task,1U<<cpu)) { kick=cpu;break; }
                if (kick!=self) core_Trace(STALL_OFFER,task,kick,0);
            } else if (task->tc_State==TS_FROZEN && GetIntETask(task) &&
                GetIntETask(task)->iet_FrozenState==TS_WAIT) {
                /* FreezeTasks() owns it. It thaws ready. */
                GetIntETask(task)->iet_FrozenState=TS_READY;
            }
            KrnSpinUnLock(&PrivExecBase(base)->TaskWaitSpinLock);
            KrnSpinUnLock(&PrivExecBase(base)->TaskReadySpinLock);
        }
    }
    ok=1;
done:
    KrnSpinUnLock(&PrivExecBase(base)->TaskRunningSpinLock);
    if (kick==self) FLAG_SCHEDSWITCH_SET;
    else if (kick<AROS_APPLE_SMP_MAX_CPUS) krnIPIPost(kick,IPI_SCHEDULE);
    EXEC_IRQFIQ_RESTORE(masks);
    return ok;
}
static uint64_t restricted_park_flags(struct Task *task,struct ExceptionContext *context,ULONG *state)
{
    unsigned int masks=EXEC_IRQFIQ_DISABLE();
    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock,NULL,SPINLOCK_MODE_READ);
    uint64_t flags=restricted_context(task)==context ? AROSAppleTaskExecution(context)->park_flags : 0;
    int active=restricted_context(task)==context && AROSAppleTaskExecution(context)->root;
    *state=active ? task->tc_State : TS_INVALID;
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);
    EXEC_IRQFIQ_RESTORE(masks);
    return flags;
}
#else
/* The single-CPU scheduler has no park point: restricted threads need the
 * SMP build.  The one-CPU build (the VM product) compiles this file and
 * answers that it cannot park. */
static int restricted_park_control(struct Task *task,struct ExceptionContext *context,
    uint64_t set,uint64_t clear)
{ (void)task;(void)context;(void)set;(void)clear;return 0; }
static uint64_t restricted_park_flags(struct Task *task,struct ExceptionContext *context,ULONG *state)
{ (void)task;(void)context;*state=TS_INVALID;return 0; }
#endif
int AROSAppleRestrictedSetWait(struct Task *task,struct ExceptionContext *context,int wait)
{
    return restricted_park_control(task,context,wait ? AROS_TASK_PARK_WAIT : 0,
        wait ? 0 : AROS_TASK_PARK_WAIT);
}
int AROSAppleRestrictedSetSuspend(struct Task *task,struct ExceptionContext *context,int suspend)
{
    return restricted_park_control(task,context,suspend ? AROS_TASK_PARK_SUSPEND : 0,
        suspend ? 0 : AROS_TASK_PARK_SUSPEND);
}
/* A suspended member whose context save has completed: its saved registers
 * stay as they are until its controller resumes it. */
int AROSAppleRestrictedParked(struct Task *task,struct ExceptionContext *context)
{
    ULONG state;
    if (!task || !context) return 0;
    uint64_t flags=restricted_park_flags(task,context,&state);
    return (flags&(AROS_TASK_PARKED|AROS_TASK_PARK_SUSPEND))==(AROS_TASK_PARKED|AROS_TASK_PARK_SUSPEND);
}
int AROSAppleRestrictedCancelPark(struct Task *task,struct ExceptionContext *context)
{
    return restricted_park_control(task,context,0,AROS_TASK_PARK_REASONS);
}
unsigned AROSAppleRestrictedWaitState(struct Task *task,struct ExceptionContext *context)
{
    ULONG state;
    unsigned result=0;
    if (!task || !context) return 0;
    uint64_t flags=restricted_park_flags(task,context,&state);
    if (state==TS_RUN || state==TS_READY || state==TS_WAIT || state==TS_FROZEN) {
        result=AROS_RESTRICTED_THREAD_ACTIVE;
        if (flags&AROS_TASK_PARK_WAIT) result|=AROS_RESTRICTED_THREAD_WAITING;
        if (flags&AROS_TASK_PARK_SUSPEND) result|=AROS_RESTRICTED_THREAD_SUSPENDED;
        if ((flags&AROS_TASK_PARKED) && state==TS_WAIT) result|=AROS_RESTRICTED_THREAD_PARKED;
    }
    return result;
}
