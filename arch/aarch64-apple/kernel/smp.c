/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include "smp.h"
#include <exec/tasks.h>
#include "platform_smp.h"
#include "page_allocator.h"
#include "memory_rendezvous.h"
#include <aros/debug.h>
#include "platform_timer_kernel.h"
#include "cpu_monitor.h"
#include "jit_protect.h"
#include "kernel_cpu.h"
#include "kernel_intr.h"
#include "kernel_ipi.h"
#include "kernel_scheduler.h"
#include <aros/apple/runtime.h>
#include <exec_platform.h>
#include "../exec/smp_api.h"
#include <proto/kernel.h>
#include "wake_route.h"
#include "rescue.h"
static void api_spin_init(spinlock_t *lock) { Kernel_49_KrnSpinInit(lock,NULL); }
static spinlock_t *api_spin_lock(spinlock_t *lock,struct Hook *hook,ULONG mode)
{ return Kernel_52_KrnSpinLock(lock,hook,mode,NULL); }
static void api_spin_unlock(spinlock_t *lock) { Kernel_53_KrnSpinUnLock(lock,NULL); }
static int api_external_exit_fence(void *task);
/* The run list moves and the calls between CPUs are the kernel's: Exec is
 * linked on its own and reaches them through this table. */
extern void core_SysCallReschedTask(struct Task *, ULONG);
extern void core_SysCallRemSwitch(void);
const struct AROSAppleExecSMPAPI AROSAppleExecSMPAPI = {
 AROS_APPLE_EXEC_SMP_API_VERSION,sizeof(struct AROSAppleExecSMPAPI),
 AROSAppleRuntimeIRQSave,AROSAppleRuntimeIRQRestore,
 api_spin_init,api_spin_lock,api_spin_unlock,
 core_SysCallReschedTask,core_SysCallRemSwitch,
 core_DoCallIPI,core_CancelCallIPIs,
 core_TryClaimCallIPI,core_CommitCallIPI,core_AbortCallIPI,
 api_external_exit_fence,AROSAppleSMPOnlineMask,api_wake_route
};
struct AROSSMPSharedState AROSSMPState;
uint64_t AROSAppleSMPBootTicks(void)
{ return __atomic_load_n(&AROSSMPState.boot_ticks,__ATOMIC_RELAXED); }
static uint32_t pending[AROS_APPLE_SMP_MAX_CPUS];
static uint32_t notify[AROS_APPLE_SMP_MAX_CPUS];
_Static_assert(sizeof(struct AROSIPIStats)==64,"IPI counters must occupy one cache line");
_Alignas(64) volatile struct AROSIPIStats AROSAppleIPIStats[AROS_APPLE_SMP_MAX_CPUS];
#define SCHEDULER_SGI AROS_SMP_SCHEDULER_IPI
uint32_t AROSAppleSMPOnlineMask(void)
{
 const struct AROSCPUTopology *t=AROSCPUMonitorTopology();
 return (t->boot_cpu < AROS_APPLE_SMP_MAX_CPUS ? 1U<<t->boot_cpu : 0)|__atomic_load_n(&AROSSMPState.online_extra,__ATOMIC_ACQUIRE);
}
uint64_t AROSAppleSMPTimeUS(void)
{
 uint64_t ticks,hz;
 /* No barrier: the scheduler and the deadlines that read this work in
  * microseconds, and the barrier cost more than the rest of the read. */
 __asm__ volatile("mrs %0,cntvct_el0; mrs %1,cntfrq_el0":"=r"(ticks),"=r"(hz));
 return hz ? (ticks/hz)*1000000U+(ticks%hz)*1000000U/hz : 0;
}
/* One owner holds PageMapLock across the rendezvous and mutation. A contender
 * cooperates while waiting, despite masked IRQ/FIQ. The participant executes
 * no allocator, DOS, device, or scheduler operation while stopped. */
#define AROS_APPLE_MEMORY_IPI (1U << 21)
_Static_assert(!((AROS_APPLE_MEMORY_IPI|AROS_APPLE_TIMER_IPI)&0x3ffU),
    "the platform's own requests must stay clear of the shared IPI_* bits");
#define MEMORY_RENDEZVOUS_TIMEOUT_US UINT64_C(100000)
/* A peer in WFI under a hypervisor can take longer than one window to run
 * (HVF deschedules idle vCPUs); its IPI is sent again each window. */
#define MEMORY_RENDEZVOUS_ARRIVAL_US UINT64_C(2000000)
static struct AROSAppleMemoryRendezvous memory_rendezvous;
static uint32_t dispatch_transition[AROS_APPLE_SMP_MAX_CPUS];
static uint32_t memory_dispatch_snapshot[AROS_APPLE_SMP_MAX_CPUS];
static void *memory_task_snapshot[AROS_APPLE_SMP_MAX_CPUS];
void AROSAppleDispatchTransition(unsigned busy)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu>=AROS_APPLE_SMP_MAX_CPUS) for(;;) __asm__ volatile("yield");
 __atomic_store_n(&dispatch_transition[cpu],busy,__ATOMIC_RELEASE);
}
/*
 * A CPU that has nothing to run does not take part in a rendezvous. Stopping
 * it meant an interrupt and, under a hypervisor, waking a virtual CPU that
 * had been descheduled: tens of microseconds for every change of a mapping,
 * and a program that starts changes mappings a hundred thousand times while
 * the other CPU is idle half of the time.
 *
 * An idle CPU executes kernel text on its own stack and reads its own
 * records, none of which a mutation changes, and the mutation's TLB and
 * cache maintenance is broadcast, so it reaches a parked CPU as well. What
 * the CPU must not do is leave the idle loop while the mutation is under
 * way. Its word says so: 0 running, 1 parked, 2 parked and held by the owner
 * of a rendezvous. The owner claims a parked CPU instead of interrupting it
 * (1 to 2) and gives it back at the end (2 to 1). Every exception a parked
 * CPU takes starts with Unpark, which waits while the word is 2 and then
 * takes it from 1 to 0; a CPU that Unpark has made running again is
 * interrupted like any other.
 */
enum { MEMORY_RUNNING, MEMORY_PARKED, MEMORY_HELD };
static struct { volatile uint32_t state, missed; } __attribute__((aligned(64)))
    memory_park[AROS_APPLE_SMP_MAX_CPUS];
static uint32_t memory_claimed;     /* the rendezvous owner's, under PageMapLock */
void AROSAppleMemoryPark(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu<AROS_APPLE_SMP_MAX_CPUS)
  __atomic_store_n(&memory_park[cpu].state,MEMORY_PARKED,__ATOMIC_RELEASE);
}
void AROSAppleMemoryUnpark(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu>=AROS_APPLE_SMP_MAX_CPUS ||
    __atomic_load_n(&memory_park[cpu].state,__ATOMIC_ACQUIRE)==MEMORY_RUNNING) return;
 for(;;) {
  uint32_t parked=MEMORY_PARKED;
  if(__atomic_compare_exchange_n(&memory_park[cpu].state,&parked,MEMORY_RUNNING,0,
      __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) break;
  if(parked==MEMORY_RUNNING) return;
  __asm__ volatile("yield" ::: "memory");
 }
 /* What a participant does when it is released. */
 if(__atomic_exchange_n(&memory_park[cpu].missed,0,__ATOMIC_ACQ_REL))
  __asm__ volatile("dsb ish; isb" ::: "memory");
}
/* Owner: take the parked CPUs out of the set to interrupt. */
static uint32_t memory_claim_parked(uint32_t mask)
{
 uint32_t claimed=0;
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu) {
  uint32_t parked=MEMORY_PARKED;
  if((mask&(UINT32_C(1)<<cpu)) &&
     __atomic_compare_exchange_n(&memory_park[cpu].state,&parked,MEMORY_HELD,0,
      __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
   __atomic_store_n(&memory_park[cpu].missed,1,__ATOMIC_RELEASE);
   /* It runs no task and is not dispatching one. */
   memory_dispatch_snapshot[cpu]=0;
   memory_task_snapshot[cpu]=NULL;
   claimed|=UINT32_C(1)<<cpu;
  }
 }
 return claimed;
}
static void memory_release_parked(void)
{
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu)
  if(memory_claimed&(UINT32_C(1)<<cpu))
   __atomic_store_n(&memory_park[cpu].state,MEMORY_PARKED,__ATOMIC_RELEASE);
 memory_claimed=0;
}
/*
 * A CPU that computes with its interrupts masked holds up every other CPU as
 * soon as one of them changes a mapping: the others have stopped and wait for
 * it. A stop longer than this says so in the log, with the CPU that came last
 * and where it took interrupts again, which is just after what it was doing.
 */
#define MEMORY_STOP_REPORT_US 2000U
#define MEMORY_STOP_REPORTS 64U
static struct { uint64_t us,pc; } memory_arrival[AROS_APPLE_SMP_MAX_CPUS];
static uint64_t memory_stop_begin,memory_stop_arrived;
static void *memory_stop_caller;
static void memory_stop_report(uint32_t peers)
{
 static unsigned reports;
 uint64_t now=AROSAppleSMPTimeUS();
 unsigned last=AROS_APPLE_SMP_MAX_CPUS;
 if(now-memory_stop_begin<MEMORY_STOP_REPORT_US || reports>=MEMORY_STOP_REPORTS) return;
 ++reports;
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu)
  if((peers&(UINT32_C(1)<<cpu)) &&
     (last==AROS_APPLE_SMP_MAX_CPUS || memory_arrival[cpu].us>memory_arrival[last].us)) last=cpu;
 bug("[SMP-MMU] CPUs stopped %u us by CPU %u for %p, %u us of it waiting for CPU %d, pc %p\n",
  (unsigned)(now-memory_stop_begin),AROSCPUCurrentIndex(),memory_stop_caller,
  (unsigned)(memory_stop_arrived-memory_stop_begin),
  last==AROS_APPLE_SMP_MAX_CPUS ? -1 : (int)last,
  last==AROS_APPLE_SMP_MAX_CPUS ? NULL : (void *)(uintptr_t)memory_arrival[last].pc);
}
static uintptr_t memory_participate(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 uint64_t token;
 while((token=AROSAppleMemoryRendezvousRequest(&memory_rendezvous,cpu))) {
  memory_dispatch_snapshot[cpu]=__atomic_load_n(&dispatch_transition[cpu],__ATOMIC_ACQUIRE);
  memory_task_snapshot[cpu]=(void *)TLS_GET(ThisTask);
  memory_arrival[cpu].us=AROSAppleSMPTimeUS();
  __asm__ volatile("mrs %0,elr_el1" : "=r"(memory_arrival[cpu].pc));
  __asm__ volatile("dsb ish" ::: "memory");
  if(!AROSAppleMemoryRendezvousEnter(&memory_rendezvous,cpu,token)) continue;
  while(AROSAppleMemoryRendezvousHeld(&memory_rendezvous,token))
   __asm__ volatile("yield" ::: "memory");
  /* The owner completes broadcast TLBI and code-cache maintenance before
   * release. Each resumed PE also needs its own context synchronization. */
  __asm__ volatile("dsb ish; isb" ::: "memory");
  AROSAppleMemoryRendezvousLeave(&memory_rendezvous,cpu,token);
 }
 return 1;
}
void AROSAppleMemoryRendezvousPoll(void)
{
 if(AROSAppleMemoryRendezvousRequest(&memory_rendezvous,AROSCPUCurrentIndex()))
  AROSAppleRuntimeSupervisor(memory_participate);
}
/* For the report of a stopped machine (rescue.c). Written by the owner of the
 * lock only, read without it: every other CPU may be waiting. */
static struct {
 const void *volatile caller;
 volatile uint64_t since,token;
 volatile uint32_t cpu,waiting;
} memory_owner;
int AROSAppleMemoryOwnerGet(struct AROSAppleMemoryOwner *owner)
{
 if(!__atomic_load_n(&AROSApplePageMapLock.held,__ATOMIC_ACQUIRE)) return 0;
 owner->caller=memory_owner.caller;
 owner->microseconds=AROSAppleSMPTimeUS()-memory_owner.since;
 owner->cpu=memory_owner.cpu;
 owner->waiting=memory_owner.waiting;
 owner->missing=0;
 uint64_t token=memory_owner.token;
 const uint64_t *slots=owner->waiting==2 ? memory_rendezvous.departed : memory_rendezvous.arrived;
 for(unsigned cpu=0;owner->waiting && cpu<32;++cpu)
  if(((uint32_t)token&(UINT32_C(1)<<cpu)) && __atomic_load_n(&slots[cpu],__ATOMIC_ACQUIRE)!=token)
   owner->missing|=UINT32_C(1)<<cpu;
 return 1;
}
uint64_t AROSApplePageMapAcquire(void)
{
 uint64_t saved=AROSAppleRuntimeIRQSave();
 uint32_t turns=0;
 for(;;) {
  AROSAppleMemoryRendezvousPoll();
  if(!__atomic_exchange_n(&AROSApplePageMapLock.held,1,__ATOMIC_ACQUIRE)) {
   if(turns>0xffffU) AROSAppleKernelLockWait(0,0);
   memory_owner.waiting=0;
   memory_owner.caller=__builtin_return_address(0);
   memory_owner.cpu=AROSCPUCurrentIndex();
   memory_owner.since=AROSAppleSMPTimeUS();
   return saved;
  }
  if((++turns&0xffffU)==0)
   AROSAppleKernelLockWait(&AROSApplePageMapLock,__builtin_return_address(0));
  __asm__ volatile("yield" ::: "memory");
 }
}
uint64_t AROSApplePageMutationBegin(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu>=32) return 0;
 uint32_t mask=AROSAppleSMPOnlineMask() & ~(UINT32_C(1)<<cpu);
 if(__atomic_load_n(&memory_rendezvous.owned,__ATOMIC_ACQUIRE)) return 0;
 memory_claimed=memory_claim_parked(mask);
 mask&=~memory_claimed;
 uint64_t token=AROSAppleMemoryRendezvousBegin(&memory_rendezvous,mask);
 if(!token) { memory_release_parked(); return 0; }
 memory_owner.token=token;
 memory_owner.waiting=1;
 if(mask) AROSAppleSMPSendIPI(AROS_APPLE_MEMORY_IPI,0,mask);
 /* A masked lock spinner sleeps in wfe; the event wakes it to poll. */
 __asm__ volatile("dsb ish; sev" ::: "memory");
 uint64_t start=AROSAppleSMPTimeUS(),window=start;
 memory_stop_begin=start;
 memory_stop_caller=__builtin_return_address(0);
 unsigned resent=0;
 uint32_t last_missing=0;
 while(!AROSAppleMemoryRendezvousAll(memory_rendezvous.arrived,token)) {
  uint64_t now=AROSAppleSMPTimeUS();
  if(now-start>=MEMORY_RENDEZVOUS_ARRIVAL_US) {
   AROSAppleMemoryRendezvousEnd(&memory_rendezvous);
   memory_release_parked();
   memory_owner.waiting=0;
   bug("[SMP-MMU] rendezvous arrival timeout after %u resends, missing %08x; no mutation\n",resent,last_missing);
   return 0;
  }
  if(now-window>=MEMORY_RENDEZVOUS_TIMEOUT_US) {
   uint32_t missing=0;
   for(unsigned peer=0;peer<32;++peer)
    if((mask&(UINT32_C(1)<<peer)) &&
       __atomic_load_n(&memory_rendezvous.arrived[peer],__ATOMIC_ACQUIRE)!=token)
     missing|=UINT32_C(1)<<peer;
   if(missing) AROSAppleSMPSendIPI(AROS_APPLE_MEMORY_IPI,0,missing);
   __asm__ volatile("dsb ish; sev" ::: "memory");
   last_missing=missing;
   window=now;++resent;
  }
  __asm__ volatile("yield" ::: "memory");
 }
 memory_stop_arrived=AROSAppleSMPTimeUS();
 memory_owner.waiting=0;
 if(resent) bug("[SMP-MMU] rendezvous arrived after %u resends\n",resent);
 return token;
}
void AROSApplePageMutationEnd(uint64_t token)
{
 memory_owner.waiting=2;
 AROSAppleMemoryRendezvousRelease(&memory_rendezvous);
 uint64_t start=AROSAppleSMPTimeUS();
 uint64_t warning_after=MEMORY_RENDEZVOUS_TIMEOUT_US;
 unsigned delayed=0;
 while(!AROSAppleMemoryRendezvousAll(memory_rendezvous.departed,token)) {
  uint64_t now=AROSAppleSMPTimeUS();
  if(now-start>=warning_after) {
   /* Mutation already happened: retain ownership until every peer has
    * synchronized. A descheduled peer can acknowledge after the warning;
    * permanently latching a timeout would strand even a completed operation. */
   bug("[SMP-MMU] waiting for rendezvous departure token=%llx\n",(unsigned long long)token);
   start=now;warning_after=MEMORY_RENDEZVOUS_ARRIVAL_US;++delayed;
  }
  /* Every other CPU has stopped for this one: nobody else can say it. */
  if(delayed>1) AROSAppleKernelRescueStuck();
  __asm__ volatile("yield" ::: "memory");
 }
 memory_owner.waiting=0;
 memory_stop_report((uint32_t)token);
 if(delayed) bug("[SMP-MMU] rendezvous departure acknowledged token=%llx\n",(unsigned long long)token);
 AROSAppleMemoryRendezvousEnd(&memory_rendezvous);
 memory_release_parked();
}
/* PageMapLock serializes the rendezvous and this target. RemTask has taken
 * the task off every run list, so no CPU dispatches it again; no task
 * storage is released until every CPU that last ran it has let go of it. */
static void *retiring_task;
static uintptr_t retirement_fence(void)
{
 uint64_t token=AROSApplePageMutationBegin();
 if(!token) return 0;
 unsigned current=AROSCPUCurrentIndex();
 uint32_t peers=AROSAppleSMPOnlineMask() & ~(UINT32_C(1)<<current);
 int detached=(void *)TLS_GET(ThisTask)!=retiring_task;
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;++cpu)
  if((peers&(UINT32_C(1)<<cpu)) &&
     (memory_dispatch_snapshot[cpu] || memory_task_snapshot[cpu]==retiring_task)) detached=0;
 if(detached) __asm__ volatile("dsb ish; tlbi vmalle1is; dsb ish; isb" ::: "memory");
 AROSApplePageMutationEnd(token);
 return detached;
}
static int api_external_exit_fence(void *task)
{
 if(!task || task==(void *)TLS_GET(ThisTask)) return 0;
 uint64_t start=AROSAppleSMPTimeUS();
 do {
  uint64_t saved=AROSApplePageMapAcquire();
  retiring_task=task;
  int detached=AROSAppleRuntimeSupervisor(retirement_fence)!=0;
  retiring_task=NULL;
  AROSAppleMemoryLockRelease(&AROSApplePageMapLock,saved);
  if(detached) return 1;
  /* A cooperative participant may have paused during dispatch. Release it
   * to finish and retry; no task memory has been reclaimed. */
  __asm__ volatile("yield" ::: "memory");
 } while(AROSAppleSMPTimeUS()-start<UINT64_C(1000000));
 return 0;
}
static uintptr_t notify_ipi(void)
{
 unsigned src=AROSCPUCurrentIndex();
 const struct AROSCPUTopology *t=AROSCPUMonitorTopology();
 if (src>=AROS_APPLE_SMP_MAX_CPUS || !AROSPlatformSMPIPIReady()) return 0;
 uint32_t mask=notify[src];
 for(unsigned cpu=0;cpu<t->count && cpu<AROS_APPLE_SMP_MAX_CPUS;cpu++)
  if(mask&(1U<<cpu)) AROSPlatformSMPSendIPI(t->cpu[cpu].affinity);
 return 1;
}
void AROSAppleSMPSendIPI(uint32_t message,uint32_t data,uint32_t mask)
{
 (void)data;
 uint64_t saved=AROSAppleRuntimeIRQSave();
 unsigned src=AROSCPUCurrentIndex();
 if(src>=AROS_APPLE_SMP_MAX_CPUS) {
  AROSAppleRuntimeIRQRestore(saved);
  return;
 }
 mask &= AROSAppleSMPOnlineMask();
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;cpu++)
  if(mask&(1U<<cpu)) {
   uint32_t bits=message&0x0fffffffU;
   uint32_t before=__atomic_fetch_or(&pending[cpu],bits,__ATOMIC_RELEASE);
   volatile struct AROSIPIStats *stats=&AROSAppleIPIStats[src];
   ++stats->sent;
   if(bits&AROS_APPLE_MEMORY_IPI) ++stats->memory;
   if(bits&AROS_APPLE_TIMER_IPI) ++stats->timer;
   if(bits&~(AROS_APPLE_MEMORY_IPI|AROS_APPLE_TIMER_IPI)) ++stats->other;
   if(!bits) ++stats->zero;
   if(bits && (before&bits)==bits) ++stats->already_pending;
  }
 notify[src]=mask;
 (void)AROSAppleRuntimeSupervisor(notify_ipi);
 AROSAppleRuntimeIRQRestore(saved);
}
/* Set by a sleep with every task frozen (aros/apple/idle.h, kernel_cpu.c):
 * a secondary core then lets its tick lapse and waits for an IPI. */
extern volatile uint32_t AROSAppleKernelTicksHeld;
static uint32_t ap_tick_lapsed[AROS_APPLE_SMP_MAX_CPUS];
static void ap_timer_arm(void);
int AROSAppleSMPHandleIPI(uint32_t id)
{
 if(id!=SCHEDULER_SGI) return 0;
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu>=AROS_APPLE_SMP_MAX_CPUS) return 1;
 uint32_t message=__atomic_exchange_n(&pending[cpu],0,__ATOMIC_ACQ_REL);
 ++AROSAppleIPIStats[cpu].received;
 if(!message) ++AROSAppleIPIStats[cpu].empty;
 /* The first IPI after a held sleep restarts this core's tick. */
 if(ap_tick_lapsed[cpu] && !__atomic_load_n(&AROSAppleKernelTicksHeld,__ATOMIC_ACQUIRE)) {
  ap_tick_lapsed[cpu]=0;
  ap_timer_arm();
 }
 if(message & AROS_APPLE_MEMORY_IPI) memory_participate();
 if(message & AROS_APPLE_TIMER_IPI) {
  EXEC_BLOCK_DISPATCH_INC;
  AROSAppleKernelTimerNotify();
  EXEC_BLOCK_DISPATCH_DEC;
 }
 handle_ipi(message & ~(AROS_APPLE_TIMER_IPI|AROS_APPLE_MEMORY_IPI),0);
 return 1;
}

/* Sequential admission: the startup handoff is reused only after readiness.
 * Runtime stacks, stop/readiness state and exception evidence are per CPU. */
struct AROSSMPHandoff AROSAppleSMPHandoff;
#define ap_handoff AROSAppleSMPHandoff
static _Alignas(64) unsigned char ap_stack[AROS_APPLE_SMP_MAX_CPUS][65536];
_Alignas(128) uint64_t AROSAppleSMPEntryTraces[AROS_APPLE_SMP_MAX_CPUS][16];
uint32_t AROSAppleSMPStartingCPU;
#define ap_cpu AROSAppleSMPStartingCPU
#define AROSAppleSMPEntryTrace AROSAppleSMPEntryTraces[ap_cpu]
int AROSAppleSMPKernelOwned(void) { return AROSPlatformSMPKernelOwned(); }
#define ap_ready AROSSMPState.cpu[ap_cpu].ready
int AROSAppleSMPNativeFIQReady(void)
{
 return __atomic_load_n(&AROSSMPState.online_extra,__ATOMIC_ACQUIRE)!=0;
}
int AROSAppleSMPIsSecondary(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 return cpu<AROS_APPLE_SMP_MAX_CPUS && cpu!=AROSCPUMonitorTopology()->boot_cpu;
}
uint64_t AROSAppleSMPTimerTicks(void)
{
 uint64_t total=0;
 for(unsigned i=0;i<AROS_APPLE_SMP_MAX_CPUS;i++)
  total+=__atomic_load_n(&AROSSMPState.cpu[i].ticks,__ATOMIC_RELAXED);
 return total;
}
extern void AROSAppleSMPEntry(void),AROSAppleSMPEntryEnd(void);
extern void AROSAppleKernelIdleLoop(void);
static void ap_timer_arm(void)
{
 uint64_t hz; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(hz));
 if (__atomic_load_n(&AROSAppleKernelTicksHeld,__ATOMIC_ACQUIRE)) {
  unsigned cpu=AROSCPUCurrentIndex();
  __asm__ volatile("msr cntv_ctl_el0,xzr; isb":::"memory");
  if(cpu<AROS_APPLE_SMP_MAX_CPUS) ap_tick_lapsed[cpu]=1;
  return;
 }
 uint64_t interval=hz/100U;
 __asm__ volatile("msr cntv_tval_el0,%0; msr cntv_ctl_el0,%1; isb"::"r"(interval),"r"(UINT64_C(1)):"memory");
 AROSPlatformSMPAfterTimerArm();
}
static void scheduler_tick(void)
{
 if (TLS_GET(ThisTask)) {
  UWORD left=TLS_GET(Elapsed);
  if(left) --left;
  TLS_SET(Elapsed,left);
  /* This CPU's own word, from its own handler. */
  if(!left) TLS_SET(ScheduleFlags,TLS_GET(ScheduleFlags)|TLSSF_Quantum|TLSSF_Switch);
 }
}
int AROSAppleSMPTick(void)
{
 ap_timer_arm();
 __atomic_add_fetch(&AROSSMPState.cpu[AROSCPUCurrentIndex()].ticks,1,__ATOMIC_RELAXED);
 /* The boot CPU looks in its own timer; it may be the one that stopped. */
 AROSAppleKernelRescueTick();
 scheduler_tick();
 return 1;
}
void AROSSMPBootTick(void)
{
 __atomic_add_fetch(&AROSSMPState.boot_ticks,1,__ATOMIC_RELAXED);
 scheduler_tick();
}
static __attribute__((noreturn)) void ap_off(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 __asm__ volatile("msr daifset,#3; msr cntv_ctl_el0,xzr; isb":::"memory");
 AROSCPUCurrentState(AROS_CPU_OFFLINE);
 AROSPlatformSMPOff(cpu);
 /* CPU_OFF must not return: keep the image owned if it does. */
 __atomic_store_n(&AROSSMPState.cpu[cpu].ready,3,__ATOMIC_RELEASE);
 for(;;) __asm__ volatile("wfe");
}
void AROSAppleSMPCheckStop(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(AROSAppleSMPIsSecondary() && __atomic_load_n(&AROSSMPState.cpu[cpu].stop,__ATOMIC_ACQUIRE) &&
    AROSAppleRuntimeLocal()->idle_active && !TLS_GET(ThisTask)) ap_off();
}
void AROSAppleSMPMain(void)
{
 __atomic_store_n(&AROSAppleSMPEntryTrace[0],3,__ATOMIC_RELEASE);
 if(!AROSCPUBindCurrent() || AROSCPUCurrentIndex()!=ap_cpu
    || !AROSPlatformSMPSecondaryInit()
    ) {
  __atomic_store_n(&ap_ready,2,__ATOMIC_RELEASE);
  ap_off();
 }
 unsigned cpu=AROSCPUCurrentIndex();
 struct AROSAppleRuntimeLocal *local=AROSAppleRuntimeLocal();
 AROSAppleJitProtectInitCPU();
 local->active=1;
 local->idle_active=1;
 TLS_SET(ThisTask,NULL);
 TLS_SET(IDNestCnt,-1);
 TLS_SET(TDNestCnt,-1);
 ap_timer_arm();
 AROSCPUCurrentState(AROS_CPU_IDLE);
 if (AROSPlatformSMPEarlyOnline())
  __atomic_fetch_or(&AROSSMPState.online_extra,1U<<cpu,__ATOMIC_RELEASE);
 __atomic_store_n(&AROSSMPState.cpu[cpu].ready,1,__ATOMIC_RELEASE);
 AROSPlatformSMPEnableInterrupts();
 AROSAppleKernelIdleLoop();
 __builtin_unreachable();
}
static unsigned admission_limit(void)
{ return AROSPlatformSMPAdmissionLimit(); }
int AROSAppleSMPPrepare(void)
{
 bug("[SMP] IPI counters version=1 at %p cpus=%u stride=%u\n",
     (void *)AROSAppleIPIStats,AROS_APPLE_SMP_MAX_CPUS,(unsigned)sizeof(struct AROSIPIStats));
 /* The shared scheduler runs soft interrupts on CPU 0 only. */
 if(AROSCPUMonitorTopology()->boot_cpu!=0)
  bug("[SMP] boot CPU is %u; soft interrupts need CPU 0 online\n",
      (unsigned)AROSCPUMonitorTopology()->boot_cpu);
 return AROSPlatformSMPPrepare();
}
static uintptr_t start_one(void)
{
 const struct AROSCPUTopology *t=AROSCPUMonitorTopology();
 if(!AROSCPUMonitorFirmwareValid() || t->boot_cpu>=AROS_APPLE_SMP_MAX_CPUS) return 0;
 unsigned method=AROSPlatformSMPStartMethod(t);
 if (!method) return 0;
 ap_cpu=AROS_APPLE_SMP_MAX_CPUS;
 for(unsigned i=0;i<t->count && i<AROS_APPLE_SMP_MAX_CPUS;i++)
  if(!(AROSAppleSMPOnlineMask()&(1U<<i)) && i!=t->boot_cpu && t->cpu[i].enabled && t->cpu[i].method==method &&
     AROSPlatformSMPEligible(t,i)) {
   ap_cpu=i;break;
  }
 if(ap_cpu==AROS_APPLE_SMP_MAX_CPUS) return 0;
 ap_handoff.sp=(uintptr_t)ap_stack[ap_cpu]+sizeof(ap_stack[ap_cpu]);
#define SAVE_SMP(reg,field) __asm__ volatile("mrs %0," #reg:"=r"(ap_handoff.field))
 SAVE_SMP(ttbr0_el1,ttbr0);SAVE_SMP(ttbr1_el1,ttbr1);SAVE_SMP(tcr_el1,tcr);
 SAVE_SMP(mair_el1,mair);SAVE_SMP(sctlr_el1,sctlr);SAVE_SMP(cntkctl_el1,cntkctl);
 for(uintptr_t p=(uintptr_t)&ap_handoff&~(uintptr_t)15;p<(uintptr_t)(&ap_handoff+1);p+=16)
  __asm__ volatile("dc cvac,%0"::"r"(p):"memory");
 for(uintptr_t p=(uintptr_t)AROSAppleSMPEntry&~(uintptr_t)15;p<(uintptr_t)AROSAppleSMPEntryEnd;p+=16)
  __asm__ volatile("dc cvac,%0"::"r"(p):"memory");
 AROSPlatformSMPCleanEntry();
 __asm__ volatile("dsb sy":::"memory");
 if(!AROSPlatformSMPStartCPU(t,ap_cpu)) return 0;
 uint64_t until=AROSAppleSMPTimeUS()+1000000U;
 while(!__atomic_load_n(&ap_ready,__ATOMIC_ACQUIRE) && AROSAppleSMPTimeUS()<until)
  __asm__ volatile("yield");
 return AROSPlatformSMPReady(ap_cpu,until);
}
uintptr_t AROSAppleSMPStart(void)
{
 while(__builtin_popcount(AROSAppleSMPOnlineMask())<admission_limit())
  if(!start_one()) return 0;
 AROSPlatformSMPStartComplete();
 extern int AROSAppleKernelDebugPutDirect(int);
 const char *s="[SMP] online mask=";
 while(*s) AROSAppleKernelDebugPutDirect(*s++);
 uint32_t mask=AROSAppleSMPOnlineMask();
 for(int shift=28;shift>=0;shift-=4)
  AROSAppleKernelDebugPutDirect("0123456789abcdef"[(mask>>shift)&15]);
 AROSAppleKernelDebugPutDirect('\n');
 return 1;
}
/* The halted CPU never answers a memory IPI again: left in the online
 * mask it made every later page-table change wait 2 s and fail, which froze
 * the whole machine after one CPU's crash. The boot CPU stays: nothing
 * runs without it. A rendezvous already waiting times out once. */
void AROSAppleSMPWithdrawSelf(void)
{
 unsigned cpu=AROSCPUCurrentIndex();
 if(cpu>=AROS_APPLE_SMP_MAX_CPUS || cpu==AROSCPUMonitorTopology()->boot_cpu) return;
 __atomic_fetch_and(&AROSSMPState.online_extra,~(1U<<cpu),__ATOMIC_RELEASE);
}
uintptr_t AROSAppleSMPStop(void)
{
 uint32_t mask=AROSAppleSMPOnlineMask() & ~(1U<<AROSCPUMonitorTopology()->boot_cpu);
 for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;cpu++)
  if(mask&(1U<<cpu)) __atomic_store_n(&AROSSMPState.cpu[cpu].stop,1,__ATOMIC_RELEASE);
 AROSAppleSMPSendIPI(0,0,mask);
 uint64_t until=AROSAppleSMPTimeUS()+1000000U;
 do {
  uint32_t left=mask;
  for(unsigned cpu=0;cpu<AROS_APPLE_SMP_MAX_CPUS;cpu++) if(mask&(1U<<cpu)) {
   if(AROSPlatformSMPStopped(cpu)) {
    __atomic_fetch_and(&AROSSMPState.online_extra,~(1U<<cpu),__ATOMIC_RELEASE);
    left&=~(1U<<cpu);
   }
  }
  if(!left) return 1;
  __asm__ volatile("yield");
 } while(AROSAppleSMPTimeUS()<until);
 return 0;
}
