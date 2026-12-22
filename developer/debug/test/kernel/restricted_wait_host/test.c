/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <aros/apple/restricted.h>
#define __AROSEXEC_SMP__ 1
typedef uint32_t ULONG;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int BOOL;
typedef uint64_t UQUAD;
typedef uintptr_t IPTR;
typedef void *APTR;
#define TRUE 1
#define FALSE 0
/* Task flags and states, IntETask flags and park reasons: the production
 * definitions, extracted by run.py. */
#include "constants.inc"
#define EXECF_CPUAffinity 1
#define SPINLOCK_MODE_READ 0
#define SPINLOCK_MODE_WRITE 1
#define IPI_SCHEDULE 1
#define AN_StackProbe 1

/* Exec lists with their sentinels, as in AROS. host_list is the fixture's:
 * it names the list a node is on, so that every list change can check that
 * the caller holds that list's lock. */
struct List;
struct Node { struct Node *ln_Succ,*ln_Pred;UBYTE ln_Type;BYTE ln_Pri;const char *ln_Name;struct List *host_list; };
struct List { struct Node *lh_Head,*lh_Tail,*lh_TailPred;UBYTE lh_Type; };
struct ExceptionContext { uint64_t saved_x18;int resume_cpu; };
struct ETask { ULONG et_UniqueID;struct ExceptionContext *et_RegFrame; };
struct IntETask { struct ETask iet_ETask;UBYTE iet_FreezeFlags;ULONG iet_FrozenState;int iet_CpuNumber;APTR iet_CpuAffinity,iet_SpareAffinity,iet_ChildAffinity;ULONG iet_QuantumLeft;BOOL iet_Evict; };
struct Task {
 struct Node tc_Node;UBYTE tc_Flags,tc_State;BYTE tc_IDNestCnt;
 ULONG tc_SigWait,tc_SigRecvd,tc_SigExcept;APTR tc_SPReg,tc_SPLower,tc_SPUpper;void *tc_Switch;
 union { struct ETask *tc_ETask; } tc_UnionETask;
};
#define GetIntETask(t) (((t)->tc_Flags&TF_ETASK) ? (struct IntETask *)(t)->tc_UnionETask.tc_ETask : NULL)
struct AROSAppleTaskExecution { uint64_t root,park_flags; };

/* The run list locks, ranked in the order they are taken in. */
typedef struct { int held,mode,rank; } spinlock_t;
struct ExecBase {
 struct List TaskReady,TaskWait,TaskRunning,TaskSpinning;
 spinlock_t TaskRunningSpinLock,TaskReadySpinLock,TaskWaitSpinLock,TaskSpinningLock;
 ULONG IntFlags,DispCount,IdleCount;
};
static struct ExecBase host_exec;
#define SysBase (&host_exec)
#define PrivExecBase(b) (b)

/* Four CPUs, each with its running task, scheduling flags and IRQ mask. */
#define HOST_CPUS 4
#define F_SWITCH 1u
#define F_PARK 2u
#define F_EVICT 4u
#define F_QUANTUM 8u
struct HostCPU { struct Task *this;unsigned flags,irq,idle;BYTE idnest;ULONG elapsed; };
static struct HostCPU cpus[HOST_CPUS];
static unsigned host_cpu,held_mask,posted[HOST_CPUS],delivered[HOST_CPUS],online=0xf;
static UQUAD host_us=1000;
static unsigned host_irq_disable(void) { unsigned prior=cpus[host_cpu].irq;cpus[host_cpu].irq=1;return prior; }
static void host_irq_restore(unsigned prior) { cpus[host_cpu].irq=prior; }
#define EXEC_IRQFIQ_DISABLE() host_irq_disable()
#define EXEC_IRQFIQ_RESTORE(m) host_irq_restore(m)
#define GetCPUNumber() ((int)host_cpu)
#define GET_THIS_TASK (cpus[host_cpu].this)
#define FLAG_SCHEDSWITCH_SET (cpus[host_cpu].flags|=F_SWITCH)
#define FLAG_SCHEDSWITCH_CLEAR (cpus[host_cpu].flags&=~F_SWITCH)
#define FLAG_SCHEDSWITCH_ISSET (cpus[host_cpu].flags&F_SWITCH)
#define FLAG_SCHEDPARK_SET (cpus[host_cpu].flags|=F_PARK)
#define FLAG_SCHEDPARK_CLEAR (cpus[host_cpu].flags&=~F_PARK)
#define FLAG_SCHEDPARK_ISSET (cpus[host_cpu].flags&F_PARK)
#define FLAG_SCHEDEVICT_SET (cpus[host_cpu].flags|=F_EVICT)
#define FLAG_SCHEDEVICT_CLEAR (cpus[host_cpu].flags&=~F_EVICT)
#define FLAG_SCHEDEVICT_ISSET (cpus[host_cpu].flags&F_EVICT)
#define FLAG_SCHEDQUANTUM_SET (cpus[host_cpu].flags|=F_QUANTUM)
#define FLAG_SCHEDQUANTUM_CLEAR (cpus[host_cpu].flags&=~F_QUANTUM)
#define FLAG_SCHEDQUANTUM_ISSET (cpus[host_cpu].flags&F_QUANTUM)
#define IDNESTCOUNT_GET (cpus[host_cpu].idnest)
#define IDNESTCOUNT_SET(x) (cpus[host_cpu].idnest=(x))
#define SCHEDELAPSED_GET (cpus[host_cpu].elapsed)
#define SCHEDELAPSED_SET(x) (cpus[host_cpu].elapsed=(x))
#define SCHEDQUANTUM_GET 4

static void KrnSpinLock(spinlock_t *lock,void *hook,int mode)
{
 (void)hook;
 /* Run list locks are taken with IRQ and FIQ masked, in their order. */
 assert(cpus[host_cpu].irq);
 assert(!lock->held);
 assert(!(held_mask>>lock->rank));
 lock->held=1;lock->mode=mode;held_mask|=1u<<lock->rank;
}
static void KrnSpinUnLock(spinlock_t *lock) { assert(lock->held);lock->held=0;held_mask&=~(1u<<lock->rank); }
static spinlock_t *lock_of(struct List *l)
{
 if (l==&host_exec.TaskRunning) return &host_exec.TaskRunningSpinLock;
 if (l==&host_exec.TaskReady) return &host_exec.TaskReadySpinLock;
 if (l==&host_exec.TaskWait) return &host_exec.TaskWaitSpinLock;
 assert(l==&host_exec.TaskSpinning);return &host_exec.TaskSpinningLock;
}
static int locked_for_write(struct List *l) { spinlock_t *s=lock_of(l);return s->held && s->mode==SPINLOCK_MODE_WRITE; }
static void NewList(struct List *l) { l->lh_Head=(struct Node *)&l->lh_Tail;l->lh_Tail=NULL;l->lh_TailPred=(struct Node *)&l->lh_Head; }
#define ForeachNode(l,n) for (n=(void *)(((struct List *)(l))->lh_Head);((struct Node *)(n))->ln_Succ;n=(void *)(((struct Node *)(n))->ln_Succ))
#define ForeachNodeSafe(l,n,n2) for (n=(void *)(((struct List *)(l))->lh_Head);(n2=(void *)(((struct Node *)(n))->ln_Succ));n=(void *)(n2))
#define GetHead(l) ((l)->lh_Head->ln_Succ ? (l)->lh_Head : NULL)
#define GetSucc(n) (((struct Node *)(n))->ln_Succ->ln_Succ ? ((struct Node *)(n))->ln_Succ : NULL)
#define IsListEmpty(l) ((l)->lh_TailPred==(struct Node *)(l))
static void Remove(struct Node *n)
{
 assert(n->host_list && locked_for_write(n->host_list));
 n->ln_Pred->ln_Succ=n->ln_Succ;n->ln_Succ->ln_Pred=n->ln_Pred;n->host_list=NULL;
}
static void Insert(struct List *l,struct Node *n,struct Node *pred)
{
 assert(!n->host_list && locked_for_write(l));
 if (!pred) pred=(struct Node *)&l->lh_Head;
 /* The tail sentinel: append. */
 if (!pred->ln_Succ) pred=l->lh_TailPred;
 n->ln_Succ=pred->ln_Succ;n->ln_Pred=pred;pred->ln_Succ->ln_Pred=n;pred->ln_Succ=n;n->host_list=l;
}
static void AddHead(struct List *l,struct Node *n) { Insert(l,n,NULL); }
static void Enqueue(struct List *l,struct Node *n)
{
 struct Node *next;
 for (next=l->lh_Head;next->ln_Succ;next=next->ln_Succ) if (next->ln_Pri<n->ln_Pri) break;
 Insert(l,n,next->ln_Pred);
}
#define SET_THIS_TASK_LOCKED(x) do { cpus[host_cpu].this=(x);AddHead(&host_exec.TaskRunning,(struct Node *)(x)); } while (0)
static void _bug(void *unused,const char *format,...) { (void)unused;(void)format; }
static void Alert(ULONG code) { (void)code;assert(!"stack alert"); }
#define AROS_UFCA(type,value,reg) value
#define AROS_UFC1NR(type,function,argument) ((void (*)(struct ExecBase *))(function))(argument)
#define AROS_SLIB_ENTRY(name,library,offset) host_##name
int host_KrnIsSuper(void) { return 1; }
#define SC_RESCHEDTASK 1
#define SC_REMSWITCH 2
static void krnSysCall2(int call,struct Task *t,ULONG state) { (void)call;(void)t;(void)state;assert(!"system call"); }
static void krnSysCall(int call) { (void)call;assert(!"system call"); }

/* The Apple platform services the restricted park code uses. */
#define AROS_APPLE_SMP_MAX_CPUS HOST_CPUS
static struct ExceptionContext context,foreign,plain;
static struct AROSAppleTaskExecution execution,foreign_execution,plain_execution;
static struct AROSAppleTaskExecution *AROSAppleTaskExecution(struct ExceptionContext *c)
{
 assert(c==&context || c==&foreign || c==&plain);
 return c==&context ? &execution : c==&foreign ? &foreign_execution : &plain_execution;
}
static int AROSAppleTaskResumeCPU(const struct ExceptionContext *c) { return c->resume_cpu; }
static uint32_t AROSAppleSMPOnlineMask(void) { return online; }
static unsigned AROSCPUCurrentIndex(void) { return host_cpu; }
static unsigned fast_mask;
static unsigned AROSCPUCapacity(unsigned cpu) { return (fast_mask & (1u<<cpu)) ? 1024 : 512; }
static int AROSCPUIdle(unsigned cpu) { return cpus[cpu].idle; }
static UQUAD AROSAppleSMPTimeUS(void) { return host_us; }
/* A remote request is posted with interrupts masked and no list lock held,
 * to another CPU. */
static void krnIPIPost(ULONG cpu,ULONG bits)
{
 assert(cpu<HOST_CPUS && cpu!=host_cpu && bits==IPI_SCHEDULE && !held_mask && cpus[host_cpu].irq);
 posted[cpu]++;
}

/* restricted.c context */
#define R_LIVE 1
struct RestrictedDomain { unsigned closing; };
struct Restricted { struct Restricted *next;struct RestrictedDomain *domain;unsigned state;struct { uint64_t channel; } service;struct Task *owner;struct ExceptionContext *owner_context;uint64_t wake_generation;uint32_t suspend_count;uint64_t wait_deadline;unsigned wait_pending,wait_result;unsigned call_active; };
static struct Restricted *restricted_slots;
struct AROSAppleRuntimeFrame { uint64_t x[4]; };
static uint64_t timed_waiters,fake_now=100;
static unsigned coordinator;
static uint64_t r_wait_clock(void) { return fake_now; }
static void r_coordinate(void) { assert(!coordinator);coordinator=1; }
static void r_uncoordinate(void) { assert(coordinator);coordinator=0; }
/* The CPU executing the trap, which r_trap_locked computes. */
static unsigned payload_cpu;
static struct Task task;
#include "actual.inc"

/* The restricted thread, its controller (CPU 0), and native tasks. */
static struct Task ctl,peer_a,peer_b,high,low,busy,busy3;
static struct IntETask iet_task,iet_ctl,iet_a,iet_b,iet_high,iet_low,iet_busy,iet_busy3;
static uint32_t aff_task,aff_cpu0,aff_cpu1,aff_cpu3;
static struct Task *const all[]={&task,&ctl,&peer_a,&peer_b,&high,&low,&busy,&busy3};
static char stack[64];
static void make(struct Task *t,struct IntETask *iet,struct ExceptionContext *c,int pri,uint32_t *aff)
{
 memset(t,0,sizeof(*t));memset(iet,0,sizeof(*iet));
 iet->iet_ETask.et_RegFrame=c;iet->iet_CpuAffinity=aff;iet->iet_CpuNumber=-1;
 t->tc_UnionETask.tc_ETask=&iet->iet_ETask;t->tc_Flags=TF_ETASK;t->tc_Node.ln_Pri=(BYTE)pri;
 t->tc_SPLower=stack;t->tc_SPReg=stack+32;t->tc_SPUpper=stack+63;t->tc_IDNestCnt=-1;
}
/* Put a task on a list the way the kernel does, under the list's lock. */
static void place(struct Task *t,ULONG state,int cpu)
{
 unsigned prior=host_irq_disable();
 struct List *l=state==TS_RUN ? &host_exec.TaskRunning : state==TS_READY ? &host_exec.TaskReady : &host_exec.TaskWait;
 KrnSpinLock(lock_of(l),NULL,SPINLOCK_MODE_WRITE);
 Enqueue(l,&t->tc_Node);t->tc_State=(UBYTE)state;
 if (state==TS_RUN) { cpus[cpu].this=t;cpus[cpu].idle=0;GetIntETask(t)->iet_CpuNumber=cpu; }
 KrnSpinUnLock(lock_of(l));host_irq_restore(prior);
}
static struct List *list_for(ULONG state)
{
 switch (state) {
 case TS_RUN:return &host_exec.TaskRunning;
 case TS_READY:return &host_exec.TaskReady;
 case TS_WAIT:case TS_FROZEN:return &host_exec.TaskWait;
 case TS_SPIN:return &host_exec.TaskSpinning;
 default:return NULL;
 }
}
/* A task's state names the list it is on; nothing is locked or masked
 * between two operations. */
static void consistent(void)
{
 assert(!held_mask);
 for (unsigned c=0;c<HOST_CPUS;++c) assert(!cpus[c].irq);
 for (size_t i=0;i<sizeof(all)/sizeof(*all);++i) {
  struct Task *t=all[i];
  if (t->tc_State==TS_REMOVED) continue;
  assert(t->tc_Node.host_list==list_for(t->tc_State));
 }
}
static int on_list(struct Task *t,struct List *l) { return t->tc_Node.host_list==l; }
static int ready_is(int n,...)
{
 va_list args;va_start(args,n);struct Node *node=host_exec.TaskReady.lh_Head;int ok=1;
 for (int i=0;i<n;++i,node=node->ln_Succ) ok&=node==&va_arg(args,struct Task *)->tc_Node;
 va_end(args);return ok && !node->ln_Succ;
}
static unsigned posted_total(void) { unsigned n=0;for (unsigned c=0;c<HOST_CPUS;++c) n+=posted[c];return n; }
static void on(unsigned cpu) { assert(!held_mask && !cpus[host_cpu].irq);host_cpu=cpu; }
/* cpu_Switch: the outgoing frame is saved before core_Switch() publishes
 * the task on a list. */
static void switch_away(void) { if (GET_THIS_TASK==&task) context.saved_x18=0x1919;core_Switch(); }
static void dispatch(void) { cpus[host_cpu].idle=!core_Dispatch(); }
static void kswitch(void) { switch_away();dispatch(); }
/* An IPI_SCHEDULE taken on its CPU: an idle CPU dispatches, a busy one
 * expires the quantum and asks the scheduler on its way out. */
static void deliver(unsigned cpu)
{
 unsigned prior=host_cpu;on(cpu);
 assert(delivered[cpu]<posted[cpu]);delivered[cpu]++;
 FLAG_SCHEDQUANTUM_SET;FLAG_SCHEDSWITCH_SET;
 if (cpus[cpu].idle) dispatch();
 else if (core_Schedule()) kswitch();
 on(prior);consistent();
}
static void reset(void)
{
 memset(&host_exec,0,sizeof(host_exec));
 NewList(&host_exec.TaskReady);NewList(&host_exec.TaskWait);NewList(&host_exec.TaskRunning);NewList(&host_exec.TaskSpinning);
 host_exec.TaskRunningSpinLock.rank=0;host_exec.TaskReadySpinLock.rank=1;
 host_exec.TaskWaitSpinLock.rank=2;host_exec.TaskSpinningLock.rank=3;
 host_exec.IntFlags=EXECF_CPUAffinity;
 memset(cpus,0,sizeof(cpus));memset(posted,0,sizeof(posted));memset(delivered,0,sizeof(delivered));
 fast_mask=0;held_mask=0;online=0xf;host_cpu=0;host_us=1000;
 context=(struct ExceptionContext){0x1818,-1};foreign=(struct ExceptionContext){0,-1};plain=(struct ExceptionContext){0,-1};
 execution=(struct AROSAppleTaskExecution){0x1000,0};foreign_execution=(struct AROSAppleTaskExecution){0x2000,0};
 plain_execution=(struct AROSAppleTaskExecution){0,0};
 /* The thread may run on CPUs 0, 1 and 3; the native tasks where named. */
 aff_task=0xb;aff_cpu0=0x1;aff_cpu1=0x2;aff_cpu3=0x8;
 make(&task,&iet_task,&context,0,&aff_task);make(&ctl,&iet_ctl,&plain,0,&aff_cpu0);
 make(&peer_a,&iet_a,&plain,0,&aff_cpu0);make(&peer_b,&iet_b,&plain,0,&aff_cpu0);
 make(&high,&iet_high,&plain,5,&aff_cpu0);make(&low,&iet_low,&plain,-1,&aff_cpu0);
 make(&busy,&iet_busy,&plain,0,&aff_cpu1);make(&busy3,&iet_busy3,&plain,0,&aff_cpu3);
 place(&ctl,TS_RUN,0);place(&task,TS_RUN,1);cpus[2].idle=cpus[3].idle=1;
 timed_waiters=0;fake_now=100;coordinator=0;
 consistent();
}
/* The thread admits its wait on CPU 1 and the trap switches it away. */
static void park_task(void)
{
 on(1);assert(AROSAppleRestrictedSetWait(&task,&context,1));kswitch();on(0);consistent();
}
static void interleavings(void)
{
 /* Wake before the context save completes: the switch finds no reason. */
 reset();on(1);assert(AROSAppleRestrictedSetWait(&task,&context,1));
 assert(AROSAppleRestrictedWaitState(&task,&context)==3);
 assert(task.tc_State==TS_RUN && on_list(&task,&host_exec.TaskRunning) && context.saved_x18==0x1818);
 on(0);assert(AROSAppleRestrictedSetWait(&task,&context,0));
 assert(!posted_total() && !(cpus[0].flags&F_SWITCH));
 on(1);switch_away();
 assert(task.tc_State==TS_READY && on_list(&task,&host_exec.TaskReady) && !execution.park_flags);
 dispatch();assert(cpus[1].this==&task && task.tc_State==TS_RUN);on(0);consistent();
 /* Wake after parking, then a repeated wake. */
 reset();park_task();
 assert(task.tc_State==TS_WAIT && on_list(&task,&host_exec.TaskWait) && context.saved_x18==0x1919 && cpus[1].idle);
 assert(AROSAppleRestrictedWaitState(&task,&context)==7);
 assert(AROSAppleRestrictedSetWait(&task,&context,0));consistent();
 assert(task.tc_State==TS_READY && on_list(&task,&host_exec.TaskReady) && !execution.park_flags && posted[1]==1);
 assert(AROSAppleRestrictedWaitState(&task,&context)==1);
 assert(AROSAppleRestrictedSetWait(&task,&context,0) && posted_total()==1);
 deliver(1);assert(cpus[1].this==&task && task.tc_State==TS_RUN && iet_task.iet_CpuNumber==1);
 /* The switch parks the thread itself, even when its CPU then runs a
  * task of higher priority and never looks at it again. */
 reset();aff_cpu0=0x3;place(&high,TS_READY,-1);park_task();
 assert(cpus[1].this==&high && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7);
}
static void placement(void)
{
 /* An un-parked thread goes before the ready tasks of its priority, after
  * the higher ones, and is marked woken until it runs. */
 reset();place(&peer_a,TS_READY,-1);place(&high,TS_READY,-1);place(&low,TS_READY,-1);place(&peer_b,TS_READY,-1);
 assert(ready_is(4,&high,&peer_a,&peer_b,&low));
 park_task();assert(cpus[1].idle && !(iet_task.iet_FreezeFlags&IETF_WOKEN));
 assert(AROSAppleRestrictedSetWait(&task,&context,0));consistent();
 assert(ready_is(5,&high,&task,&peer_a,&peer_b,&low));
 assert(iet_task.iet_FreezeFlags&IETF_WOKEN);
 deliver(1);assert(cpus[1].this==&task && !(iet_task.iet_FreezeFlags&IETF_WOKEN));
 assert(ready_is(4,&high,&peer_a,&peer_b,&low));
}
static void kicks(void)
{
 /* CPU 1 runs another task once the thread has parked; CPU 2 is idle but
  * outside the thread's affinity; CPU 3 is idle and may run it. */
 reset();place(&busy,TS_READY,-1);park_task();assert(cpus[1].this==&busy);
 assert(AROSAppleRestrictedSetWait(&task,&context,0));
 assert(posted[3]==1 && !posted[1] && !posted[2] && !(cpus[0].flags&F_SWITCH));
 deliver(3);assert(cpus[3].this==&task && task.tc_State==TS_RUN && iet_task.iet_CpuNumber==3);
 /* Every CPU that may run it is busy: this CPU asks for a switch and the
  * thread waits its turn on the ready list. */
 reset();place(&busy,TS_READY,-1);place(&busy3,TS_RUN,3);park_task();
 assert(AROSAppleRestrictedSetWait(&task,&context,0));
 assert(!posted_total() && (cpus[0].flags&F_SWITCH) && task.tc_State==TS_READY);
 /* A context saved to resume on CPU 2 goes there, whatever the affinity. */
 reset();place(&busy,TS_READY,-1);park_task();context.resume_cpu=2;
 assert(AROSAppleRestrictedSetWait(&task,&context,0));
 assert(posted[2]==1 && posted_total()==1);
 deliver(2);assert(cpus[2].this==&task && iet_task.iet_CpuNumber==2);
}
static void wake_placement(void)
{
 /* Prefer an eligible faster CPU to the last CPU. */
 reset();park_task();fast_mask=1U<<3;
 assert(idle_cpu_for(&task,0)==3);
 /* At equal capacity, keep the last CPU even if another comes first. */
 iet_task.iet_CpuNumber=3;fast_mask=0;
 assert(idle_cpu_for(&task,0)==3 && iet_task.iet_CpuNumber==3);
 /* A faster CPU outside the mask does not take this task. */
 iet_task.iet_CpuNumber=1;fast_mask=1U<<2;
 assert(idle_cpu_for(&task,0)==1);
 /* A higher priority wake eligible locally stays local. */
 task.tc_Node.ln_Pri=5;
 assert(wake_target(&task)==-1);
 aff_task=1U<<1;
 assert(wake_target(&task)==1);
}
static void native_signal(void)
{
 /* A native wake (an exception signal, for one) makes the parked thread
  * ready; dispatch finds its reason and parks it again. */
 reset();park_task();
 core_ReschedTask(&task,TS_READY);consistent();
 assert(task.tc_State==TS_READY && (iet_task.iet_FreezeFlags&IETF_WOKEN));
 assert(AROSAppleRestrictedWaitState(&task,&context)==3);
 assert(posted[1]==1 && posted_total()==1);
 deliver(1);
 assert(cpus[1].idle && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7);
 assert(AROSAppleRestrictedSetWait(&task,&context,0) && posted[1]==2 && posted_total()==2);
 deliver(1);assert(cpus[1].this==&task && task.tc_State==TS_RUN);
}
static void ownership(void)
{
 reset();on(1);assert(!AROSAppleRestrictedSetWait(&task,&foreign,1) && !execution.park_flags);
 assert(!AROSAppleRestrictedWaitState(&task,&foreign));
 execution.root=0;assert(!AROSAppleRestrictedSetWait(&task,&context,1));execution.root=0x1000;
 /* Only the running thread admits its own wait. */
 on(0);assert(!AROSAppleRestrictedSetWait(&task,&context,1) && !execution.park_flags);
 /* RemTask() of the thread running on CPU 1. */
 core_ReschedTask(&task,TS_REMOVED);assert(task.tc_State==TS_REMOVED && iet_task.iet_Evict);
 assert(!AROSAppleRestrictedSetWait(&task,&context,0));
 assert(!AROSAppleRestrictedWaitState(&task,&context));consistent();
 /* Ordinary native tasks: no reason of the platform's, Wait() parks them. */
 reset();assert(!restricted_park(&ctl,1) && !restricted_park(&peer_a,0));
 peer_a.tc_Flags=0;assert(!restricted_park(&peer_a,1));
 FLAG_SCHEDPARK_SET;ctl.tc_SigWait=1;kswitch();consistent();
 assert(ctl.tc_State==TS_WAIT && ctl.tc_SigWait==1 && !plain_execution.park_flags && cpus[0].idle);
 /* FreezeTasks() owns a frozen parked thread: the wake is remembered and
  * the thread thaws ready. */
 reset();park_task();core_ReschedTask(&task,TS_FROZEN);consistent();
 assert(task.tc_State==TS_FROZEN && iet_task.iet_FrozenState==TS_WAIT);
 assert(AROSAppleRestrictedSetWait(&task,&context,0));consistent();
 assert(task.tc_State==TS_FROZEN && on_list(&task,&host_exec.TaskWait) && !posted_total());
 assert(iet_task.iet_FrozenState==TS_READY);
 core_ReschedTask(&task,TS_THAW);consistent();
 assert(task.tc_State==TS_READY && on_list(&task,&host_exec.TaskReady));
 /* Frozen while it parks: marked on CPU 1, frozen parked by its switch. */
 reset();on(1);assert(AROSAppleRestrictedSetWait(&task,&context,1));on(0);
 core_ReschedTask(&task,TS_FROZEN);assert(task.tc_State==TS_RUN && (iet_task.iet_FreezeFlags&IETF_FREEZE_PENDING));
 on(1);kswitch();on(0);consistent();
 assert(task.tc_State==TS_FROZEN && iet_task.iet_FrozenState==TS_WAIT && (execution.park_flags&AROS_TASK_PARKED) && cpus[1].idle);
 assert(AROSAppleRestrictedWaitState(&task,&context)==3);
 assert(AROSAppleRestrictedSetWait(&task,&context,0) && iet_task.iet_FrozenState==TS_READY && !posted_total());
 core_ReschedTask(&task,TS_THAW);consistent();assert(task.tc_State==TS_READY);
}
static void generations(void)
{
 reset();struct RestrictedDomain domain={0},other={0};
 struct Restricted slot={.domain=&domain,.state=R_LIVE,.service={17},.owner=&task,.owner_context=&context};restricted_slots=&slot;
 payload_cpu=3;on(1);
 struct AROSAppleRuntimeFrame frame={0};assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_THREAD_INFO)==1);
 assert(frame.x[0]==17 && frame.x[1]==0 && frame.x[2]==3);
 assert(!r_wake_channel(&other,17) && !r_wake_channel(&domain,18));
 assert(r_wake_channel(&domain,17) && slot.wake_generation==1);
 frame.x[0]=0;assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT)==1 && !frame.x[0] && !execution.park_flags);
 frame.x[0]=1;assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT)==2 && frame.x[0]==1);
 kswitch();on(0);assert(r_wake_channel(&domain,17));assert(slot.wake_generation==2 && task.tc_State==TS_READY);
 slot.wake_generation=UINT64_MAX;assert(!r_wake_channel(&domain,17) && slot.wake_generation==UINT64_MAX);
 frame.x[0]=UINT64_MAX;assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT)==1 && !frame.x[0]);
 /* Domain close wakes a parked member. */
 reset();slot=(struct Restricted){.domain=&domain,.state=R_LIVE,.service={17},.owner=&task,.owner_context=&context};park_task();domain.closing=1;
 assert(!r_wake_channel(&domain,17));r_cancel_waiters(&domain);consistent();
 assert(task.tc_State==TS_READY && !execution.park_flags && posted[1]==1);
 restricted_slots=NULL;
}
static void suspend_reset(struct Restricted *slot,struct RestrictedDomain *domain)
{
 reset();*slot=(struct Restricted){.domain=domain,.state=R_LIVE,.service={17},.owner=&task,.owner_context=&context};
 restricted_slots=slot;
}
static void suspension(void)
{
 struct RestrictedDomain domain={0},other={0};struct Restricted slot;
 /* A running member: its CPU is asked to switch, and the switch parks it. */
 suspend_reset(&slot,&domain);
 assert(r_suspend_channel(&other,17,0)==-1 && r_suspend_channel(&domain,18,0)==-1);
 assert(r_suspend_channel(&domain,17,0)==0 && slot.suspend_count==1);
 assert(posted[1]==1 && task.tc_State==TS_RUN && AROSAppleRestrictedWaitState(&task,&context)==9);
 deliver(1);assert(cpus[1].idle && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13);
 assert(AROSAppleRestrictedParked(&task,&context));
 assert(r_suspend_channel(&domain,17,1)==1 && task.tc_State==TS_READY && !execution.park_flags && posted[1]==2);
 deliver(1);assert(cpus[1].this==&task && task.tc_State==TS_RUN);
 /* Resumed before its CPU took the request: nothing is parked. */
 suspend_reset(&slot,&domain);
 assert(r_suspend_channel(&domain,17,0)==0 && r_suspend_channel(&domain,17,1)==1);
 deliver(1);assert(cpus[1].this==&task && task.tc_State==TS_RUN && !execution.park_flags);
 /* A ready member is parked at once; nested counts. */
 suspend_reset(&slot,&domain);on(1);switch_away();cpus[1].this=NULL;cpus[1].idle=1;on(0);
 assert(task.tc_State==TS_READY);
 assert(r_suspend_channel(&domain,17,0)==0 && task.tc_State==TS_WAIT && !posted_total());
 assert(r_suspend_channel(&domain,17,0)==1 && slot.suspend_count==2);
 assert(r_suspend_channel(&domain,17,1)==2);
 assert(slot.suspend_count==1 && task.tc_State==TS_WAIT && !posted_total());
 assert(r_suspend_channel(&domain,17,1)==1 && task.tc_State==TS_READY && posted[1]==1);
 assert(r_suspend_channel(&domain,17,1)==0 && posted_total()==1);
 /* Wake while suspended. */
 suspend_reset(&slot,&domain);park_task();
 assert(r_suspend_channel(&domain,17,0)==0 && AROSAppleRestrictedWaitState(&task,&context)==15);
 assert(r_wake_channel(&domain,17));
 assert(task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13);
 assert(r_suspend_channel(&domain,17,1)==1 && task.tc_State==TS_READY);
 /* Resume while waiting. */
 suspend_reset(&slot,&domain);park_task();
 r_suspend_channel(&domain,17,0);assert(r_suspend_channel(&domain,17,1)==1);
 assert(task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7);
 assert(r_wake_channel(&domain,17) && task.tc_State==TS_READY);
 /* Close cancels the count and the wait. */
 suspend_reset(&slot,&domain);park_task();
 r_suspend_channel(&domain,17,0);r_suspend_channel(&domain,17,0);domain.closing=1;r_cancel_waiters(&domain);
 assert(slot.suspend_count==0 && task.tc_State==TS_READY && !execution.park_flags);
 assert(r_suspend_channel(&domain,17,1)==-1);domain.closing=0;
 /* External freeze owns the state; only where it thaws to changes. */
 suspend_reset(&slot,&domain);park_task();
 r_suspend_channel(&domain,17,0);core_ReschedTask(&task,TS_FROZEN);
 assert(r_wake_channel(&domain,17) && task.tc_State==TS_FROZEN && iet_task.iet_FrozenState==TS_WAIT);
 assert(r_suspend_channel(&domain,17,1)==1 && task.tc_State==TS_FROZEN && iet_task.iet_FrozenState==TS_READY && !posted_total());
 core_ReschedTask(&task,TS_THAW);consistent();assert(task.tc_State==TS_READY);
 /* Inside its own handler the count alone keeps it out. */
 suspend_reset(&slot,&domain);slot.call_active=1;
 assert(r_suspend_channel(&domain,17,0)==0 && slot.suspend_count==1 && !execution.park_flags && !posted_total());
 /* Count overflow and an inactive context. */
 suspend_reset(&slot,&domain);slot.suspend_count=UINT32_MAX;
 assert(r_suspend_channel(&domain,17,0)==-1 && slot.suspend_count==UINT32_MAX && !execution.park_flags);
 execution.root=0;slot.suspend_count=0;assert(r_suspend_channel(&domain,17,0)==-1);
 consistent();restricted_slots=NULL;
}
static void timed_reset(struct Restricted *slot,struct RestrictedDomain *domain,struct AROSAppleRuntimeFrame *frame)
{
 reset();*domain=(struct RestrictedDomain){0};
 *slot=(struct Restricted){.domain=domain,.state=R_LIVE,.service={17},.owner=&task,.owner_context=&context};
 restricted_slots=slot;memset(frame,0,sizeof(*frame));on(1);
}
/* The thread admits a timed wait on CPU 1. */
static void timed_arm(struct Restricted *slot,struct AROSAppleRuntimeFrame *frame,uint64_t duration)
{
 on(1);frame->x[0]=slot->wake_generation;frame->x[1]=duration;
 assert(payload(slot,frame,&task,&context,AROS_RESTRICTED_WAIT_FOR)==2 && frame->x[0]==1);
 assert(slot->wait_pending && !slot->wait_result && slot->wait_deadline==fake_now+duration && timed_waiters==1);
}
static void timed_park(void) { on(1);kswitch();on(0);consistent(); }
static void timeouts(void)
{
 struct Restricted slot;struct RestrictedDomain domain;struct AROSAppleRuntimeFrame frame;
 assert(r_wait_microseconds(1500000,3000000)==500000);
 assert(r_wait_microseconds(1,1000000)==1);
 assert(r_wait_microseconds(123,0)==UINT64_MAX && r_wait_microseconds(123,UINT64_MAX)==UINT64_MAX);
 assert(r_wait_microseconds(UINT64_MAX,1)==UINT64_MAX);
 timed_reset(&slot,&domain,&frame);frame.x[1]=0;
 assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT_FOR)==1 && frame.x[0]==2 && !timed_waiters && !slot.wait_pending);
 frame.x[0]=0;frame.x[1]=UINT64_MAX;
 assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT_FOR)==1 && !frame.x[0] && !timed_waiters);
 timed_arm(&slot,&frame,50);frame.x[0]=0;frame.x[1]=10;
 assert(payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT_FOR)==1 && !frame.x[0] && slot.wait_deadline==150 && timed_waiters==1);
 timed_park();fake_now=149;AROSAppleRestrictedExpireWaits();
 assert(task.tc_State==TS_WAIT && !slot.wait_result && timed_waiters==1);
 fake_now=150;AROSAppleRestrictedExpireWaits();
 assert(task.tc_State==TS_READY && slot.wait_result==2 && slot.wait_pending && !timed_waiters);
 assert(posted[1]==1);
 r_deliver_wait(&slot,&frame);assert(frame.x[0]==2 && !slot.wait_pending && !slot.wait_result);
 frame.x[0]=77;r_deliver_wait(&slot,&frame);assert(frame.x[0]==77);
 /* Expiry before the save. */
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,1);fake_now=101;on(0);
 AROSAppleRestrictedExpireWaits();r_deliver_wait(&slot,&frame);on(1);switch_away();on(0);
 assert(frame.x[0]==2 && task.tc_State==TS_READY && !timed_waiters);
 /* Wake before the deadline, then at it. */
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,50);timed_park();fake_now=149;
 assert(r_wake_channel(&domain,17));fake_now=200;AROSAppleRestrictedExpireWaits();r_deliver_wait(&slot,&frame);
 assert(frame.x[0]==1 && slot.wake_generation==1 && !timed_waiters);
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,50);timed_park();fake_now=150;
 assert(r_wake_channel(&domain,17));r_deliver_wait(&slot,&frame);
 assert(frame.x[0]==2 && slot.wake_generation==1 && !timed_waiters);
 /* Expiry while suspended. */
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,50);timed_park();
 assert(r_suspend_channel(&domain,17,0)==0);fake_now=150;AROSAppleRestrictedExpireWaits();
 assert(task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13 && slot.wait_result==2 && !timed_waiters);
 assert(r_wake_channel(&domain,17));assert(slot.wait_result==2);
 assert(r_suspend_channel(&domain,17,1)==1);r_deliver_wait(&slot,&frame);assert(frame.x[0]==2);
 /* Close. */
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,50);timed_park();
 domain.closing=1;r_cancel_waiters(&domain);fake_now=200;AROSAppleRestrictedExpireWaits();
 frame.x[0]=77;r_deliver_wait(&slot,&frame);assert(frame.x[0]==77 && !slot.wait_pending && !timed_waiters && !slot.wait_deadline);
 /* A retired slot gives its timer back. */
 timed_reset(&slot,&domain,&frame);timed_arm(&slot,&frame,50);slot.owner_context=NULL;r_clear_wait(&slot);
 fake_now=200;on(0);AROSAppleRestrictedExpireWaits();assert(!timed_waiters && !slot.wait_pending && !slot.wait_deadline);
 consistent();restricted_slots=NULL;
}
/* Two actual switch-outs, long on E0 and short on E1. P3 is idle. */
static void pair_ready(unsigned mode)
{
 reset();
 memset(recent,0,sizeof(recent));
 AROSApplePlacementControl=(struct AROSApplePlacement){.policy=mode};
 iet_ctl.iet_ETask.et_UniqueID=11;iet_task.iet_ETask.et_UniqueID=12;
 aff_cpu0=9;fast_mask=8;
 core_dispatched_us[0]=1000;core_dispatched_us[1]=3900;
 host_us=4000;switch_away();on(1);switch_away();cpus[1].this=NULL;cpus[1].idle=1;on(0);
 assert(ready_is(2,&ctl,&task));
 consistent();
}
static void pair_policy(void)
{
 struct AROSApplePlacement *c=&AROSApplePlacementControl;
 pair_ready(AROS_PLACE_OFF);dispatch();
 assert(cpus[0].this==&ctl && !c->samples && !c->offers);
 pair_ready(AROS_PLACE_OBSERVE);dispatch();
 assert(cpus[0].this==&ctl && c->candidates==1 && !c->offers);
 pair_ready(AROS_PLACE_PAIR);dispatch();
 assert(c->samples==2 && c->long_runs==1 && c->candidates==1 && c->offers==1);
 assert(cpus[0].this==&task && posted[3]==1 && posted_total()==1 && ready_is(1,&ctl));
 deliver(3);assert(cpus[3].this==&ctl && c->landed==1 && !c->missed);
 /* A late IPI cannot make the E core skip the same task twice. */
 pair_ready(AROS_PLACE_PAIR);dispatch();host_us+=100;kswitch();
 assert(cpus[0].this==&ctl && c->offers==1 && c->missed==1);
 for (int i=0;i<16;++i) {
  pair_ready(AROS_PLACE_PAIR);
  switch (i) {
   case 0:aff_cpu0=1;break;
   case 1:aff_task=2;break;
   case 2:task.tc_Node.ln_Pri=-1;break;
   case 3:iet_ctl.iet_FreezeFlags=IETF_WOKEN;break;
   case 4:iet_task.iet_FreezeFlags=IETF_WOKEN;break;
   case 5:context.resume_cpu=0;break;
   case 6:execution.park_flags=AROS_TASK_PARK_SUSPEND;break;
   case 7:online&=~8U;break;
   case 8:place(&busy3,TS_RUN,3);break;
   case 9:fast_mask=0;break;
   case 10:host_us+=16001;break;
   case 11:c->policy+=4;break;
   case 12:iet_task.iet_ETask.et_UniqueID+=256;break;
   case 13:task.tc_Flags|=TF_EXCEPT;break;
   case 14:recent[12].duration=500;break;
   case 15:recent[11].duration=999;break;
  }
  dispatch();assert(cpus[0].this==&ctl && !c->candidates && !c->offers);
  consistent();
 }
 c->policy=AROS_PLACE_OFF;
}
static void live_affinity(void)
{
 uint32_t target=8;
 /* CPU 0 moves the only runnable task on CPU 1 to idle CPU 3. */
 reset();
 assert(SetTaskAffinity(&task,&target));
 assert(posted[1]==1 && !posted[3]);
 deliver(1);
 assert(cpus[1].idle && task.tc_State==TS_READY && posted[3]==1);
 deliver(3);
 assert(cpus[3].this==&task && iet_task.iet_CpuNumber==3);
 /* The UI may set its own mask after it starts its workers. */
 reset();
 assert(SetTaskAffinity(NULL,&target) && posted[0]==1 && !posted[3]);
 deliver(0);assert(cpus[0].idle && posted[3]==1);
 deliver(3);assert(cpus[3].this==&ctl && iet_ctl.iet_CpuNumber==3);
 /* A mask widened again before delivery cancels the need to leave. */
 reset();assert(SetTaskAffinity(&task,&target));
 assert(SetTaskAffinity(&task,(APTR)TASKAFFINITY_ANY));
 deliver(1);assert(cpus[1].this==&task && !posted[3]);
 /* No kick for an allowed owner, nor for an ordinary waiter. */
 reset();target=10;
 assert(SetTaskAffinity(&task,&target) && !posted_total());
 target=8;park_task();
 assert(SetTaskAffinity(&task,&target) && !posted_total());
 assert(AROSAppleRestrictedSetWait(&task,&context,0) && posted[3]==1);
 deliver(3);assert(cpus[3].this==&task);
 /* An eligible local replacement still triggers exactly one offer. */
 reset();place(&busy,TS_READY,-1);
 assert(SetTaskAffinity(&task,&target));deliver(1);
 assert(cpus[1].this==&busy && posted[3]==1 && posted_total()==2);
 deliver(3);assert(cpus[3].this==&task);
 /* A saved local scheduler context takes precedence until it unwinds. */
 reset();context.resume_cpu=1;
 assert(SetTaskAffinity(&task,&target));deliver(1);
 assert(cpus[1].this==&task && task.tc_State==TS_RUN && !posted[3]);
 /* A hole inside the CPU range is not a usable mask. */
 reset();online=0xb;target=4;
 assert(!SetTaskAffinity(&task,&target) && aff_task==0xb);
 assert(!SetTaskChildAffinity(&task,&target) && !iet_task.iet_ChildAffinity);
 target=12;
 assert(SetTaskChildAffinity(&task,&target));
 assert(*(uint32_t *)iet_task.iet_ChildAffinity==12);
 assert(SetTaskChildAffinity(&task,NULL));
 assert(SetTaskAffinity(&task,&target));
 deliver(1);assert(!posted[2] && posted[3]==1);deliver(3);
}
int main(void)
{
 interleavings();placement();kicks();wake_placement();native_signal();ownership();generations();suspension();timeouts();
 pair_policy();
 live_affinity();
 puts("PASS wait scheduler interleavings");
}
