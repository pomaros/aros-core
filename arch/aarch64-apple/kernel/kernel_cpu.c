/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: Save and restore Apple AArch64 task contexts.
 */

#include <aros/apple/runtime.h>
#include <aros/debug.h>

#include <exec/execbase.h>
#include <exec/tasks.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include <aros/aarch64/cpucontext.h>

#include "kernel_cpu.h"
#include "jit_protect.h"
#include "platform_cpu.h"
#include "cpu_monitor.h"
#include "kernel_intr.h"
#include "kernel_scheduler.h"
#include "kernel_intern.h"
#if defined(__AROSEXEC_SMP__)
#include "../exec/tls.h"
#include "smp.h"
#include "kernel_ipi.h"
#endif
#include <etask.h>
#include "task_accounting.h"
#include "task_tls.h"
int AROSAppleRestrictedExecutionCheck(struct Task *, struct AROSAppleTaskExecution *);
#include "restricted.h"

extern int AROSAppleKernelDebugPutDirect(int chr);

#define TASK_SPSR_ALLOWED UINT64_C(0xf00003c0)
#define TASK_SPSR_STEP UINT64_C(0x00200000)
#define TASK_SPSR_IRQ_MASK UINT64_C(0x80)
#define TASK_SPSR_FIQ_MASK UINT64_C(0x40)

/*
 * The one rule for a task's I and F bits, applied wherever the kernel returns
 * to a task: masked while the task is inside Disable() (its nesting count is
 * at or above zero), otherwise per the current IRQ and FIQ readiness. The
 * saved SPSR never decides, so a task first dispatched before the timer armed
 * cannot keep F for good, and a task that continues without a switch (the
 * same task after Reschedule() or an interrupt) is treated like a dispatched
 * one.
 */
void cpu_ApplyTaskMasks(uint64_t *spsr, int nesting)
{
    *spsr = (*spsr & ~(TASK_SPSR_IRQ_MASK | TASK_SPSR_FIQ_MASK)) |
        AROSAppleRequiredTaskMasks(AROSAppleRuntimeLocal(), nesting);
}

/*
 * The running task's masks for a frame about to return to it. Only a frame
 * that returns to EL0t is a task's: a SysCall or interrupt may have replaced
 * the frame with the idle context (enter_idle, EL1h, its own masks) while
 * the vector still says lower EL, and ThisTask then names a sleeping task.
 */
void cpu_ApplyCurrentTaskMasks(uint64_t *spsr)
{
    /* Early EL1 interrupts have no task TLS yet. */
    if ((*spsr & UINT64_C(0x1f)) != 0)
        return;
#if defined(__AROSEXEC_SMP__)
    struct Task *task = TLS_GET(ThisTask);
    int nesting = TLS_GET(IDNestCnt);
#else
    struct Task *task = SysBase != NULL ? GET_THIS_TASK : NULL;
    int nesting = SysBase != NULL ? SysBase->IDNestCnt : -1;
#endif

    if (task == NULL)
        return;
    cpu_ApplyTaskMasks(spsr, nesting);
}

uint64_t cpu_RequiredCurrentTaskMasks(void)
{
#if defined(__AROSEXEC_SMP__)
    int nesting = AROSCPUCurrentIndex() != AROS_CPU_MAX && TLS_GET(ThisTask) != NULL ?
        TLS_GET(IDNestCnt) : -1;
#else
    int nesting = SysBase != NULL && SysBase->ThisTask != NULL ?
        SysBase->IDNestCnt : -1;
#endif
    return AROSAppleRequiredIRQMasks(AROSAppleRuntimeLocal(), nesting);
}

static _Noreturn void dispatch_contract_halt(void)
{
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static struct ExceptionContext *task_context(struct Task *task)
{
    struct ETask *etask;

    if (task == NULL || (task->tc_Flags & TF_ETASK) == 0)
        return NULL;
    etask = task->tc_UnionETask.tc_ETask;
    if (etask == NULL)
        return NULL;
    return etask->et_RegFrame;
}

#if defined(__AROSEXEC_SMP__)
/*
 * Whether the frame may lie inside a multi-instruction access to this CPU's
 * Exec state (task_tls.h). Only a system call is known not to: the SVC is a
 * boundary no such access spans. Trusted code interrupted anywhere else may
 * hold this CPU's block address. Restricted code has no access to it.
 */
static int frame_resumes_here(const regs_t *regs)
{
    uint64_t trusted = AROSAppleRuntimeLocal()->trusted_ttbr0;

    if (trusted != 0 && regs->entry_ttbr0 != trusted)
        return 0;
    /* Lower-EL synchronous vector, exception class SVC from AArch64. */
    return !(regs->vector == 8 && ((regs->esr >> 26) & 0x3f) == 0x15);
}
#endif

/* The frame into the task's saved context; 0 when it has none. */
int cpu_SaveContext(regs_t *regs, struct Task *task)
{
    struct ExceptionContext *context = task_context(task);
    uint32_t index;

    if (regs == NULL || context == NULL || context->fpuContext == NULL)
        return 0;
    AROSAppleRestrictedCheckStack(regs, task);
    /* x0-x28, x18 included: native x18 is ordinary task state. */
    for (index = 0; index < 29; ++index)
        context->x[index] = regs->x[index];
    context->fp = regs->x[29];
    context->lr = regs->x[30];
    context->sp = regs->sp;
    context->pc = regs->elr;
    context->cpsr = (uint32_t)regs->spsr;
    context->Flags |= ECF_FPU;
#if defined(__AROSEXEC_SMP__)
    /* An exception that runs over a context naming a CPU holds the task
     * there until it returns (task_exception_enter). */
    if (AROSAppleTaskExceptCPU(context) >= 0)
        AROSAppleTaskResumeCPUSet(context, AROSAppleTaskExceptCPU(context));
    else
        AROSAppleTaskResumeCPUSet(context, frame_resumes_here(regs) ? GetCPUNumber() : -1);
#endif
    for (index = 0; index < 66; ++index)
        ((volatile uint64_t *)context->fpuContext)[index] = regs->simd[index];
    if (AROSAppleTaskExecution(context)->root)
        AROSAppleTaskExecution(context)->user_tls = regs->task_tls;
    task->tc_SPReg = (APTR)(uintptr_t)regs->sp;
    return 1;
}

void cpu_Switch(regs_t *regs)
{
    struct Task *task = SysBase != NULL ? GET_THIS_TASK : NULL;
#if defined(__AROSEXEC_SMP__)
    /* A task another CPU's RemTask() has asked for goes whatever it had
     * forbidden: it is not coming back (core_EvictTask). */
    if (TLS_GET(TDNestCnt)>=0 && task != NULL && task->tc_State != TS_REMOVED)
        bug("[SCHED] switching forbidden task=%p td=%ld pc=%llx lr=%llx esr=%llx\n",
            task,(long)TLS_GET(TDNestCnt),(unsigned long long)regs->elr,
            (unsigned long long)regs->x[30],(unsigned long long)regs->esr);
    AROSAppleDispatchTransition(1);
#endif

    if (!cpu_SaveContext(regs, task))
        dispatch_contract_halt();
#if !defined(__AROSEXEC_SMP__)
    AppleTaskSwitch(GetIntETask(task),AppleTaskCounter(),AppleTaskFrequency());
#endif
    /* The saved context is complete before core_Switch() puts the task on
     * a list another CPU takes from. */
    core_Switch();
}

/*
 * The idle context.
 *
 * cpu_Dispatch runs inside an exception taken from a task, on the kernel
 * stack, with every interrupt masked by the exception entry. When no task is
 * ready, the only thing that can make one ready is an interrupt, above all
 * the timer FIQ that wakes timer.device clients. Waiting here with interrupts
 * masked therefore waits forever: the first moment every task sleeps, the
 * system never comes back (seen as a desktop freeze on a window-drag press,
 * when the one busy task blocked on the layers lock).
 *
 * Instead the dispatcher returns to a two-instruction EL1 loop that waits for
 * an interrupt with the ready lines unmasked. An interrupt taken from that
 * loop arrives on a current-EL vector; its handler calls cpu_IdleInterrupted,
 * which dispatches directly. It must never take the ordinary exit path:
 * ThisTask still names the last task, which is waiting, and cpu_Switch would
 * save the idle registers over that task's context.
 */
__asm__(
    ".text\n"
    ".balign 16\n"
    ".global AROSAppleKernelIdleLoop\n"
    ".type AROSAppleKernelIdleLoop, %function\n"
    "AROSAppleKernelIdleLoop:\n"
    "1:  wfi\n"
    "    b 1b\n"
    ".size AROSAppleKernelIdleLoop, . - AROSAppleKernelIdleLoop\n");
extern void AROSAppleKernelIdleLoop(void);

#if defined(__AROSEXEC_SMP__) && defined(AROS_VM_GUEST) && AROS_VM_GUEST
/*
 * Idle polling, for a virtual machine.
 *
 * Under a hypervisor WFI leaves the guest: the virtual CPU's host thread
 * sleeps, and waking it costs a host thread wake-up, then the interrupt
 * controller accesses of the IPI on both CPUs, each one more exit. A
 * restricted domain's thread and its controller call each other across two
 * CPUs thousands of times a second, and every call paid that wake-up.
 *
 * So an idle CPU first watches a word of its own for a short while. A CPU
 * that makes a task ready for it stores IDLE_KICKED there instead of sending
 * the interrupt (cpu_IdleKick); the loop sees it and enters the kernel with
 * an SVC, which dispatches exactly as an interrupt taken from the idle loop
 * does. When the watch expires the loop halts the word and falls into the
 * WFI loop, and wakes cost what they did before.
 *
 * No wake is lost: the dispatcher arms the word, then looks at the ready
 * list once more before it returns to the loop, and a waker queues its task
 * before it looks at the word.
 */
#define IDLE_POLLING_AVAILABLE 1
/* 2 ms: a restricted domain's calls come in bursts a few milliseconds apart.
 * With 200 us most wakes found the CPU halted and paid the IPI; a page load
 * sent 2,200 a second and the IPI write alone took 30% of a CPU. */
#define IDLE_POLL_US UINT64_C(2000)
#define IDLE_KICK_SVC 0xa5f0
enum { IDLE_HALTED, IDLE_POLLING, IDLE_KICKED };
static struct { volatile uint32_t state; } __attribute__((aligned(64)))
    idle_poll[AROS_APPLE_SMP_MAX_CPUS];
/* x0 = this CPU's word, x1 = virtual counter value that ends the watch. */
__asm__(
    ".text\n"
    ".balign 16\n"
    ".type AROSAppleKernelIdlePoll, %function\n"
    "AROSAppleKernelIdlePoll:\n"
    "1:  ldr w2, [x0]\n"
    "    cmp w2, #2\n"
    "    b.eq 3f\n"
    "    yield\n"
    "    mrs x3, cntvct_el0\n"
    "    cmp x3, x1\n"
    "    b.lo 1b\n"
    "2:  ldxr w2, [x0]\n"
    "    cmp w2, #1\n"
    "    b.ne 3f\n"
    "    stxr w3, wzr, [x0]\n"
    "    cbnz w3, 2b\n"
    "    b AROSAppleKernelIdleLoop\n"
    "3:  clrex\n"
    "    svc #0xa5f0\n"
    "    b AROSAppleKernelIdleLoop\n"
    ".size AROSAppleKernelIdlePoll, . - AROSAppleKernelIdlePoll\n");
extern void AROSAppleKernelIdlePoll(void);
_Static_assert(IDLE_KICKED == 2 && IDLE_POLLING == 1 && IDLE_HALTED == 0 &&
    IDLE_KICK_SVC == 0xa5f0, "the idle poll loop is written with these values");

/* The frame returns to the idle loop: make it the watching one. */
static void idle_poll_arm(regs_t *regs)
{
    unsigned cpu = AROSCPUCurrentIndex();
    uint32_t halted = IDLE_HALTED;
    uint64_t now, frequency;

    if (cpu >= AROS_APPLE_SMP_MAX_CPUS)
        return;
    __atomic_compare_exchange_n(&idle_poll[cpu].state, &halted, IDLE_POLLING, 0,
        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(now));
    regs->x[0] = (uint64_t)(uintptr_t)&idle_poll[cpu].state;
    regs->x[1] = now + frequency * IDLE_POLL_US / UINT64_C(1000000);
    regs->elr = (uint64_t)(uintptr_t)AROSAppleKernelIdlePoll;
}
/* A task was selected: nobody may count on this CPU's watch any more. A
 * request announced through the word in the meantime (krnIPIPortRaise)
 * was sent no interrupt; this CPU sends itself one, and takes it as soon
 * as the task it returns to allows. */
static void idle_poll_disarm(void)
{
    unsigned cpu = AROSCPUCurrentIndex();

    if (cpu < AROS_APPLE_SMP_MAX_CPUS &&
        __atomic_exchange_n(&idle_poll[cpu].state, IDLE_HALTED, __ATOMIC_SEQ_CST) == IDLE_KICKED)
        AROSAppleSMPSendIPI(0, 0, 1U << cpu);
}
int cpu_IdleKick(unsigned cpu)
{
    uint32_t state = IDLE_POLLING;

    if (cpu >= AROS_APPLE_SMP_MAX_CPUS)
        return 0;
    return __atomic_compare_exchange_n(&idle_poll[cpu].state, &state, IDLE_KICKED, 0,
        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) || state == IDLE_KICKED;
}
int cpu_IdleInterrupted(regs_t *regs);
int cpu_IdleKicked(regs_t *regs)
{
    unsigned cpu = AROSCPUCurrentIndex();

    if (regs == NULL || regs->vector != 4 ||
        ((regs->esr >> 26) & UINT64_C(0x3f)) != UINT64_C(0x15) ||
        (regs->esr & UINT64_C(0xffff)) != IDLE_KICK_SVC)
        return 0;
    /* Refused when this CPU is not idle: nothing but the loop issues it. */
    if (AROSAppleRuntimeLocal()->idle_active == 0 || cpu >= AROS_APPLE_SMP_MAX_CPUS)
        return 0;
    /* The kick is taken: a request posted from here on interrupts. Then
     * the requests it announced, as the IPI handler would take them. */
    __atomic_store_n(&idle_poll[cpu].state, IDLE_HALTED, __ATOMIC_SEQ_CST);
    handle_ipi(0, 0);
    if (!cpu_IdleInterrupted(regs))
        return 0;
    cpu_ApplyCurrentTaskMasks(&regs->spsr);
    return 1;
}
#else
int cpu_IdleKick(unsigned cpu) { (void)cpu; return 0; }
int cpu_IdleKicked(regs_t *regs) { (void)regs; return 0; }
#endif

/* 0 decide at the next entry, 1 plain WFI, 2 deep WFI. The desktop hold
 * writes it to compare the two (chosen aros,idle-ab). */
volatile uint32_t AROSAppleKernelIdleMode;
/* Non-zero while a sleep holds the secondary cores' ticks (smp.c). */
volatile uint32_t AROSAppleKernelTicksHeld;

/* Entries into the idle loop, for observers. */
volatile uint64_t AROSAppleKernelIdleEntries;

/* EL1h with SP_EL1; debug and SError masked; IRQ and FIQ per readiness. */
#define IDLE_SPSR_EL1H UINT64_C(0x305)

/* The SPSR the last dispatched task resumed with; read by the coldstart
 * proof right after a wait to check the mask rule. */
volatile uint64_t AROSAppleKernelLastDispatchSPSR;

volatile uint32_t AROSAppleKernelIdleTraceEnable;
/* The direct debug sink is not a multicore console. Keep optional idle
 * diagnostics on the BSP, with single-owner counters and no AP interleaving. */
static int idle_trace_owner(void)
{
#if defined(__AROSEXEC_SMP__)
    return AROSCPUCurrentIndex() == AROSCPUMonitorTopology()->boot_cpu;
#else
    return 1;
#endif
}
static uint32_t enter_idle_trace;
static void idle_trace_puts(const char *text);
static void idle_trace_hex(const char *label, uint64_t value);

static void enter_idle(regs_t *regs)
{
    uint32_t index;

    /* Idle is not the last sleeping task and must not retain its TCB. */
    AROSAArch64WriteTaskPointer(0);
    regs->task_tls = 0;
    AROSAppleRuntimeLocal()->kernel_tls = 0;
    if (AROSAppleRuntimeLocal()->trusted_ttbr0)
        regs->return_ttbr0 = AROSAppleRuntimeLocal()->trusted_ttbr0;
    /* No task owns an idle core's EL0 JIT write permission. A task that
     * yielded inside its write scope regains it only on its own dispatch. */
    AROSAppleJitRestore(NULL);
    for (index = 0; index < 31; ++index)
        regs->x[index] = 0;
    /* EL1h returns keep SP_EL1 as it is after the frame pops: the kernel
     * stack top. The loop uses no stack; the next exception frames below. */
    if (AROSAppleKernelIdleMode != 1 && AROSAppleKernelIdleMode != 2)
        AROSAppleKernelIdleMode = AROSPlatformDefaultIdleMode();
    ++AROSAppleKernelIdleEntries;
    regs->elr = AROSPlatformIdleEntry(AROSAppleKernelIdleMode);
    regs->spsr = IDLE_SPSR_EL1H;
    if (AROSAppleRuntimeLocal()->irq_ready == 0)
        regs->spsr |= TASK_SPSR_IRQ_MASK;
    if (AROSAppleRuntimeLocal()->fiq_ready == 0)
        regs->spsr |= TASK_SPSR_FIQ_MASK;
    AROSAppleRuntimeLocal()->idle_active = 1;
#if defined(__AROSEXEC_SMP__)
    TLS_SET(ThisTask, NULL);
    TLS_SET(IDNestCnt, -1);
    TLS_SET(TDNestCnt, -1);
    /* Nothing to run: no rendezvous needs this CPU until it wakes. */
    AROSAppleMemoryPark();
#endif
    AROSCPUCurrentState(AROS_CPU_IDLE);
    if (idle_trace_owner() && AROSAppleKernelIdleTraceEnable != 0 && enter_idle_trace < 12) {
        struct Task *this = SysBase != NULL ? GET_THIS_TASK : NULL;
        uint64_t ctl, cval, now;

        ++enter_idle_trace;
        __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl));
        __asm__ volatile("mrs %0, cntv_cval_el0" : "=r"(cval));
        __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(now));
        idle_trace_hex("[KT] enter-idle fiq_ready=0x", AROSAppleRuntimeLocal()->fiq_ready);
        idle_trace_hex(" irq_ready=0x", AROSAppleRuntimeLocal()->irq_ready);
        idle_trace_hex(" spsr=0x", regs->spsr);
        idle_trace_hex(" cntv_ctl=0x", ctl);
        idle_trace_hex(" cval=0x", cval);
        idle_trace_hex(" now=0x", now);
        idle_trace_hex(" idnest=0x", SysBase != NULL ?
            (uint64_t)(uint8_t)IDNESTCOUNT_GET : 0);
        idle_trace_puts(" this=");
        idle_trace_puts(this != NULL && this->tc_Node.ln_Name != NULL ?
            this->tc_Node.ln_Name : "?");
        AROSAppleKernelDebugPutDirect('\n');
    }
}

/* Bounded trace of what an interrupt taken from the idle loop dispatched. */
static uint32_t idle_trace;

static void idle_trace_puts(const char *text)
{
    while (*text != 0)
        AROSAppleKernelDebugPutDirect(*text++);
}

static void idle_trace_hex(const char *label, uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    int shift;

    idle_trace_puts(label);
    for (shift = 60; shift >= 0; shift -= 4)
        AROSAppleKernelDebugPutDirect(digits[(value >> shift) & 0xfU]);
}

int cpu_IdleInterrupted(regs_t *regs)
{
    uint32_t refused = 0;

    /* Current-EL vectors are 0..7; the idle loop runs at EL1h (4..7). */
    if (regs == NULL || regs->vector >= 8)
        return 0;
    if (AROSAppleRuntimeLocal()->idle_active == 0)
        refused = 1;
    if (!refused) {
        AROSCPUCurrentState(AROS_CPU_BUSY);
        /* Software interrupts raised by the handler run before any task
         * does, exactly as core_ExitInterrupt orders them for a task: on
         * the boot CPU alone when there are several. */
        if (SysBase != NULL)
            core_RunSoftInts();
        cpu_Dispatch(regs);
    }
    if (idle_trace_owner() && idle_trace < 12) {
        struct Task *this = SysBase != NULL ? GET_THIS_TASK : NULL;

        ++idle_trace;
        idle_trace_hex("[KT] idle-int vector=0x", regs->vector);
        idle_trace_hex(" refused=0x", refused);
        idle_trace_hex(" dispatched=0x", refused ? 0 : (AROSAppleRuntimeLocal()->idle_active == 0));
#if !defined(__AROSEXEC_SMP__)
        idle_trace_hex(" ready_nonempty=0x", SysBase != NULL &&
            SysBase->TaskReady.lh_Head->ln_Succ != NULL);
#endif
        idle_trace_hex(" spsr=0x", regs->spsr);
        idle_trace_puts(" this=");
        idle_trace_puts(this != NULL && this->tc_Node.ln_Name != NULL ?
            this->tc_Node.ln_Name : "?");
        idle_trace_hex(" state=0x", this != NULL ? this->tc_State : 0);
        AROSAppleKernelDebugPutDirect('\n');
    }
    return refused ? 0 : 1;
}

/*
 * Task exceptions.
 *
 * Signal() raises a task's exception (TF_EXCEPT) when a signal in its
 * tc_SigExcept arrives, and the handler in tc_ExceptCode must then run in
 * the task, as the task, before the task goes on with what it was doing.
 * The dispatcher sees the flag when it is about to resume the task. It
 * copies the context it would resume to the task's stack, below that
 * context's stack pointer, and resumes the task in task_exception_entry()
 * instead: in the task's mode, with its own TLS and masks, and the copy as
 * argument. There Exec's Exception() calls the handlers; the handler may do
 * whatever the task may do, wait included, and need not return (pthread
 * parks a worker in one for good). Once it has returned the task asks, with
 * a system call, to resume the copy, which cpu_TaskExceptionReturn() checks
 * and puts back in place of the call's own frame.
 *
 * A context saved inside an access to a CPU's Exec state resumes on that
 * CPU only (task_tls.h). An exception over such a context holds the task
 * on that CPU until the copy is resumed; one over a context saved at a
 * system call lets it go anywhere. Restricted threads run no Exec code and
 * take no exception here.
 */
struct AROSAppleTaskExceptionFrame {
    uint64_t x[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t spsr;
    uint64_t simd[66];
    /* The frame's address, the task and TASK_EXCEPTION_MAGIC, combined */
    uint64_t check;
    /* The task's exception hold before this one (AROS_TASK_EXCEPT_CPU_MASK) */
    uint32_t hold;
    uint32_t reserved;
};
_Static_assert(sizeof(struct AROSAppleTaskExceptionFrame) % 16 == 0,
    "task exception frame keeps the stack aligned");

#define TASK_EXCEPTION_MAGIC UINT64_C(0x7a5ce7ce97105e00)
/* Left untouched below the interrupted stack pointer */
#define TASK_EXCEPTION_GAP UINT64_C(128)
/* What must be left below the frame for the handler; with less the
 * exception waits for the stack to unwind */
#define TASK_EXCEPTION_STACK_MIN UINT64_C(4096)

static uint64_t task_exception_check(uint64_t frame, struct Task *task)
{
    return TASK_EXCEPTION_MAGIC ^ frame ^ (uint64_t)(uintptr_t)task;
}

/* Runs in the task, as the task: never in kernel context. */
static void __attribute__((noreturn, used))
task_exception_entry(struct AROSAppleTaskExceptionFrame *frame)
{
    /* Exception() is entered with interrupts off, and leaves them so */
    Disable();
    Exception();
    Enable();
    for (;;) {
        register uint64_t x0 __asm__("x0") = (uint64_t)(uintptr_t)frame;

        __asm__ volatile("svc %1" : "+r"(x0) :
            "i"(TASK_EXCEPTION_RETURN_SVC) : "memory", "cc");
        /* Refused: there is no context to go back to */
        bug("[KRN] task %p: exception frame %p refused\n",
            FindTask(NULL), frame);
        Wait(0);
    }
}

/* cpu_Dispatch: resume the task in its exception handler first */
static void task_exception_enter(regs_t *regs, struct Task *task,
    struct ExceptionContext *context)
{
    struct AROSAppleTaskExceptionFrame *frame;
    uint64_t sp = (regs->sp - TASK_EXCEPTION_GAP -
        sizeof(struct AROSAppleTaskExceptionFrame)) & ~UINT64_C(15);
    uint32_t index;

    if (sp >= regs->sp || task->tc_SPLower == NULL ||
        sp < (uint64_t)(uintptr_t)task->tc_SPLower + TASK_EXCEPTION_STACK_MIN)
        return;
    frame = (struct AROSAppleTaskExceptionFrame *)(uintptr_t)sp;
    for (index = 0; index < 31; ++index)
        frame->x[index] = regs->x[index];
    frame->sp = regs->sp;
    frame->pc = regs->elr;
    frame->spsr = regs->spsr & TASK_SPSR_ALLOWED;
    for (index = 0; index < 66; ++index)
        frame->simd[index] = regs->simd[index];
    frame->check = task_exception_check(sp, task);
    frame->hold = context->Flags & AROS_TASK_EXCEPT_CPU_MASK;
    frame->reserved = 0;
#if defined(__AROSEXEC_SMP__)
    /* The dispatcher honoured the CPU the context names: this one */
    if (AROSAppleTaskResumeCPU(context) >= 0)
        AROSAppleTaskExceptCPUSet(context, AROSAppleTaskResumeCPU(context));
#endif
    /*
     * Exception() takes every raised signal, whenever it was raised: a
     * Signal() from another CPU that sets the flag again before then is
     * served by this call, one after it by the next dispatch.
     */
    __atomic_fetch_and(&task->tc_Flags, (UBYTE)~TF_EXCEPT, __ATOMIC_ACQ_REL);
    regs->x[0] = sp;
    regs->x[29] = 0;
    regs->x[30] = 0;
    regs->sp = sp;
    regs->elr = (uint64_t)(uintptr_t)task_exception_entry;
    task->tc_SPReg = (APTR)(uintptr_t)sp;
}

int cpu_TaskExceptionReturn(regs_t *regs)
{
    struct Task *task = SysBase != NULL ? GET_THIS_TASK : NULL;
    struct ExceptionContext *context = task_context(task);
    struct AROSAppleTaskExceptionFrame *frame;
    uint64_t sp = regs->x[0];
    uint32_t index;

    if (context == NULL || AROSAppleTaskExecution(context)->root ||
        (sp & UINT64_C(15)) != 0 || sp < regs->sp ||
        sp < (uint64_t)(uintptr_t)task->tc_SPLower ||
        sp + sizeof(*frame) > (uint64_t)(uintptr_t)task->tc_SPUpper)
        return 0;
    frame = (struct AROSAppleTaskExceptionFrame *)(uintptr_t)sp;
    if (frame->check != task_exception_check(sp, task) ||
        frame->sp <= sp || frame->sp > (uint64_t)(uintptr_t)task->tc_SPUpper)
        return 0;
#if defined(__AROSEXEC_SMP__)
    if (AROSAppleTaskExceptCPU(context) >= 0 &&
        AROSAppleTaskExceptCPU(context) != GetCPUNumber())
        bug("[KRN] task %p: exception held on CPU %d returns on CPU %d\n",
            task, AROSAppleTaskExceptCPU(context), GetCPUNumber());
#endif
    frame->check = 0;
    context->Flags = (context->Flags & ~AROS_TASK_EXCEPT_CPU_MASK) |
        (frame->hold & AROS_TASK_EXCEPT_CPU_MASK);
    for (index = 0; index < 31; ++index)
        regs->x[index] = frame->x[index];
    regs->sp = frame->sp;
    regs->elr = frame->pc;
    regs->spsr = frame->spsr & TASK_SPSR_ALLOWED;
    for (index = 0; index < 66; ++index)
        regs->simd[index] = frame->simd[index];
    /* Interrupts as the task's nesting says now, back where it was */
    cpu_ApplyCurrentTaskMasks(&regs->spsr);
    task->tc_SPReg = (APTR)(uintptr_t)regs->sp;
    return 1;
}

void cpu_Dispatch(regs_t *regs)
{
    struct ExceptionContext *context;
    struct Task *task;
    uint32_t index;
#if defined(__AROSEXEC_SMP__)
    AROSAppleDispatchTransition(1);
#endif
#if defined(IDLE_POLLING_AVAILABLE)
    unsigned idle_poll_rescanned = 0;
#endif

    if (regs == NULL)
        dispatch_contract_halt();
#if defined(IDLE_POLLING_AVAILABLE)
dispatch_again:
#endif
    task = core_Dispatch();
    if (task == NULL) {
        enter_idle(regs);
#if defined(__AROSEXEC_SMP__)
#if defined(IDLE_POLLING_AVAILABLE)
        /* Arm the watch, then look once more: a task queued before the
         * word said "polling" was not announced through it. */
        idle_poll_arm(regs);
        if (!idle_poll_rescanned) {
            idle_poll_rescanned = 1;
            goto dispatch_again;
        }
#endif
        AROSAppleDispatchTransition(0);
#endif
        return;
    }
    AROSAppleRuntimeLocal()->idle_active = 0;
#if defined(__AROSEXEC_SMP__)
    /* A task after all, in the same pass that had parked the CPU. */
    AROSAppleMemoryUnpark();
#endif
#if defined(IDLE_POLLING_AVAILABLE)
    idle_poll_disarm();
#endif
    /* core_Dispatch() has recorded this CPU in the task before it made the
     * task TS_RUN for the other CPUs to see. */
    AROSCPUCurrentState(AROS_CPU_BUSY);
    context = task_context(task);
    if (context == NULL || context->sp == 0 || context->pc == 0 ||
        (context->Flags & ECF_FPU) == 0 || context->fpuContext == NULL)
        dispatch_contract_halt();
    for (index = 0; index < 29; ++index)
        regs->x[index] = context->x[index];
    regs->x[29] = context->fp;
    regs->x[30] = context->lr;
    regs->sp = context->sp;
    regs->elr = context->pc;
    /* The masks never come from the task's saved SPSR: a task first
     * dispatched before the timer armed (the Initial CLI, every
     * startup-script process) would otherwise keep F set for good and never
     * see the timer FIQ it sleeps on. They come from the task's own nesting
     * first: a task that did Disable() and then Wait() resumes with both
     * lines masked, as core_Dispatch restores its IDNestCnt (Cli masks I and
     * F alike here); otherwise from the current readiness, as enter_idle and
     * the Sti SVC do. */
    regs->spsr = (uint64_t)context->cpsr & TASK_SPSR_ALLOWED;
    /* A debugged restricted thread keeps its pending single step. */
    if (AROSAppleTaskExecution(context)->root)
        regs->spsr |= (uint64_t)context->cpsr & TASK_SPSR_STEP;
    for (index = 0; index < 66; ++index)
        regs->simd[index] =
            ((const volatile uint64_t *)context->fpuContext)[index];
    /* A controller may close a domain after its last save while this task
     * waits on a scheduler list. Validate the restored frame after dispatch
     * released the task lock, before choosing its return root and TLS. The
     * cancellation path replaces the frame with the retained native return. */
    AROSAppleRestrictedCheckStack(regs, task);
    cpu_ApplyTaskMasks(&regs->spsr, task->tc_IDNestCnt);
    AROSAppleKernelLastDispatchSPSR = regs->spsr;
    task->tc_SPReg = (APTR)(uintptr_t)regs->sp;
    AROSAppleJitRestore(task);
#if !defined(__AROSEXEC_SMP__)
    AppleTaskDispatch(GetIntETask(task),AppleTaskCounter());
#endif
    /* core_Dispatch has selected this task on this CPU: its TLS anchor's
     * address, the same on every CPU for the task's whole life. */
    AROSAppleTaskTLSRestore(context);
    regs->task_tls = AROSAArch64ReadTaskPointer();
    AROSAppleRuntimeLocal()->kernel_tls = regs->task_tls;
    if (AROSAppleRuntimeLocal()->trusted_ttbr0)
        regs->return_ttbr0 = AROSAppleRuntimeLocal()->trusted_ttbr0;
    if (AROSAppleTaskExecution(context)->root &&
        AROSAppleRestrictedExecutionCheck(task, AROSAppleTaskExecution(context))) {
        regs->return_ttbr0 = AROSAppleTaskExecution(context)->root;
        regs->task_tls = AROSAppleTaskExecution(context)->user_tls;
    }
    AROSAppleRestrictedDebugArm(regs,
        AROSAppleTaskExecution(context)->root ? AROSAppleTaskExecution(context)->domain : NULL);
    /* A raised exception runs before the task goes on */
    if ((task->tc_Flags & TF_EXCEPT) && !AROSAppleTaskExecution(context)->root)
        task_exception_enter(regs, task, context);
#if defined(__AROSEXEC_SMP__)
    AROSAppleDispatchTransition(0);
#endif
}
