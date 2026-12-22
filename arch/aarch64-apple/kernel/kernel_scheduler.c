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
static int wake_target(struct Task *);
#define CORE_SCHEDULER_WAKE_TARGET(task) wake_target(task)
static int idle_cpu_for(struct Task *,unsigned);
#include <aros/apple/placement.h>
static void placement_sample(struct Task *, unsigned);
static struct Task *placement_dispatch(struct Task *, unsigned, int *);
#define CORE_SCHEDULER_SAMPLE(task,cpu) placement_sample(task,cpu)
#define CORE_SCHEDULER_PLACE(task,cpu,kick) placement_dispatch(task,cpu,kick)
#define CORE_SCHEDULER_LEFT_TARGET(task,cpu) idle_cpu_for(task,(unsigned)(cpu))
#define CORE_SCHEDULER_KICK(cpu) krnIPIPost((unsigned)(cpu),IPI_SCHEDULE)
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
 * Where a woken task goes. The ready list is shared; an IPI only tells a CPU
 * to look at it. A CPU that is idle looks at it anyway on its way out of the
 * interrupt that brought it here, and one that runs a task of lower priority
 * than the woken one is preempted by Signal(). In any other case the task
 * would wait until some CPU happens to look: its own CPU's next switch, or a
 * tick. So the wake is offered to an idle CPU that may run it, the most
 * capable first (on the M1 the Firestorm cores before the Icestorm ones),
 * and among equals the CPU it last ran on, whose caches may still hold it.
 *
 * A CPU that takes one task and leaves others offers the first that an idle
 * CPU may run (core_Dispatch()): a CPU woken by an interrupt that readied
 * several tasks runs only one of them.
 *
 * With no idle CPU the task waits its turn on the ready list, as before.
 * Interrupting a busy CPU costs it a forced switch for nothing more than
 * a tick would give.
 */
static int idle_cpu_for(struct Task *task,unsigned self)
{
    uint32_t online=AROSAppleSMPOnlineMask();
    int last=GetIntETask(task) ? (int)GetIntETask(task)->iet_CpuNumber : -1;
    unsigned cpu,best=AROS_APPLE_SMP_MAX_CPUS,best_capacity=0;
    for (cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu) {
        unsigned capacity;
        if (cpu==self || !(online&(1U<<cpu)) || !AROSCPUIdle(cpu) ||
            !core_AffinityMatch(task,1U<<cpu)) continue;
        capacity=AROSCPUCapacity(cpu);
        if (capacity>best_capacity || (capacity==best_capacity && (int)cpu==last)) {
            best=cpu;best_capacity=capacity;
        }
    }
    return best<AROS_APPLE_SMP_MAX_CPUS ? (int)best : -1;
}
/* A bounded hint, never a task reference. All accesses to the samples
 * hold TaskRunning for writing. Collisions discard a hint. */
struct AROSApplePlacement AROSApplePlacementControl = {
    .version = AROS_PLACEMENT_VERSION, .size = sizeof(struct AROSApplePlacement)
};
struct PlacementSample {
    uint64_t at;
    uint32_t id, policy, duration;
    int target;
};
static struct PlacementSample recent[256];

static inline unsigned placement_policy(void)
{
    return __atomic_load_n(&AROSApplePlacementControl.policy, __ATOMIC_ACQUIRE);
}

/* One writer at a time under TaskRunning, readers in the diagnostic. */
static inline void placement_count(uint64_t *value)
{
    __atomic_store_n(value, __atomic_load_n(value, __ATOMIC_RELAXED)+1, __ATOMIC_RELAXED);
}

static inline uint32_t placement_id(struct Task *t)
{
    return GetIntETask(t) ? t->tc_UnionETask.tc_ETask->et_UniqueID : 0;
}

static void placement_sample(struct Task *task, unsigned cpu)
{
    unsigned policy=placement_policy(), mode=policy&AROS_PLACE_MASK;
    if ((mode!=AROS_PLACE_OBSERVE && mode!=AROS_PLACE_PAIR) ||
        cpu>=32 || !core_dispatched_us[cpu]) return;
    uint32_t id=placement_id(task);
    if (!id) return;
    uint64_t now=CORE_SCHEDULER_TIME_US(), start=core_dispatched_us[cpu];
    if (now<start) return;
    uint64_t elapsed=now-start;
    recent[id%256]=(struct PlacementSample){
        now,id,policy,elapsed>UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed,-1
    };
    placement_count(&AROSApplePlacementControl.samples);
    if (elapsed>=1000) placement_count(&AROSApplePlacementControl.long_runs);
}

static struct PlacementSample *placement_lookup(struct Task *t, unsigned policy)
{
    uint32_t id=placement_id(t);
    struct PlacementSample *s=&recent[id%256];
    return id && s->id==id && s->policy==policy ? s : NULL;
}

static int placement_protected(struct Task *t)
{
    return (t->tc_Flags&TF_EXCEPT) || resume_cpu(t)>=0 ||
        (__atomic_load_n(&GetIntETask(t)->iet_FreezeFlags,__ATOMIC_ACQUIRE) &
         (IETF_WOKEN|IETF_FREEZE_PENDING));
}

/* Offer a long-running head once, only when we can keep working locally.
 * No reservations. If the target loses the race, the head remains first.
 * Only consider two adjacent, ordinary ready tasks of equal priority. */
static struct Task *placement_dispatch(struct Task *head,unsigned cpu,int *kick)
{
    unsigned policy=placement_policy(), mode=policy&AROS_PLACE_MASK;
    if (mode!=AROS_PLACE_OBSERVE && mode!=AROS_PLACE_PAIR) return head;
    struct PlacementSample *a=placement_lookup(head,policy);
    if (!a) return head;
    if (a->target>=0) {
        placement_count((unsigned)a->target==cpu ? &AROSApplePlacementControl.landed :
                        &AROSApplePlacementControl.missed);
        a->id=0;
        return head;
    }
    if (a->duration<1000 || head!=(struct Task *)GetHead(&SysBase->TaskReady) ||
        placement_protected(head)) return head;
    struct Task *peer=(struct Task *)GetSucc(head);
    if (!peer || peer->tc_Node.ln_Pri!=head->tc_Node.ln_Pri) return head;
    struct PlacementSample *b=placement_lookup(peer,policy);
    if (!b || b->target>=0 || b->duration>=500 || placement_protected(peer) ||
        !core_AffinityMatch(peer,1U<<cpu) || restricted_park(peer,FALSE)) return head;
    uint64_t now=CORE_SCHEDULER_TIME_US();
    if (now-a->at>16000 || now-b->at>16000) return head;
    int dest=idle_cpu_for(head,cpu);
    if (dest<0 || AROSCPUCapacity((unsigned)dest)<=AROSCPUCapacity(cpu)) return head;
    placement_count(&AROSApplePlacementControl.candidates);
    if (mode==AROS_PLACE_OBSERVE) return head;
    a->target=dest;
    *kick=dest;
    placement_count(&AROSApplePlacementControl.offers);
    core_Trace(STALL_OFFER,head,dest,0);
    return peer;
}

/* Called with the ready list locked, the task just queued there. */
static int wake_target(struct Task *task)
{
    unsigned self=AROSCPUCurrentIndex();
    struct Task *running;
    if (self>=AROS_APPLE_SMP_MAX_CPUS || AROSCPUIdle(self)) return -1;
    running=GET_THIS_TASK;
    if (running && running->tc_State==TS_RUN &&
        task->tc_Node.ln_Pri>running->tc_Node.ln_Pri && core_AffinityMatch(task,1U<<self))
        return -1;
    return idle_cpu_for(task,self);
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
                int idle;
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
                idle=idle_cpu_for(task,self);
                kick=idle>=0 ? (unsigned)idle : self;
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
