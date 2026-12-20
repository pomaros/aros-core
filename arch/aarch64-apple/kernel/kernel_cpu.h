/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: Apple AArch64 kernel CPU and syscall contract.
 */

#ifndef AROS_AARCH64_APPLE_KERNEL_CPU_H
#define AROS_AARCH64_APPLE_KERNEL_CPU_H

#include <aros/config.h>
#include <exec/interrupts.h>
#include <aros/apple/runtime.h>

#define TASKUSAGE_WINDOW 1000000

#if defined(__AROSEXEC_SMP__)
#include "../exec/tls.h"
static inline int GetCPUNumber(void) { return (int)TLS_GET(CPUNumber); }
#else
static inline int GetCPUNumber(void) { return 0; }
#endif

#define EXCEPTIONS_COUNT AROS_APPLE_RUNTIME_VECTOR_COUNT

/* Public prefix of the owned context; private task TLS lives in task_tls.h. */
#define AROSCPUContext ExceptionContext

/* The live scheduler frame is the runtime vector frame. */
typedef struct AROSAppleRuntimeFrame regs_t;

/*
 * An interrupt handler that ran on a current-EL vector calls this before
 * returning. When the CPU was in the dispatcher's idle context it dispatches
 * whatever the handler made ready (or re-enters idle) and returns nonzero;
 * otherwise it does nothing and returns zero.
 */
int cpu_IdleInterrupted(regs_t *regs);
/* Idle polling (virtual machines): cpu_IdleKick announces a ready task to an
 * idle CPU that still watches for one, and returns 0 when the CPU needs an
 * interrupt instead; cpu_IdleKicked handles the loop's entry into the kernel. */
int cpu_IdleKick(unsigned cpu);
int cpu_IdleKicked(regs_t *regs);

struct AROSAppleSIMDContext {
    uint64_t words[66];
};

_Static_assert(sizeof(struct AROSAppleSIMDContext) ==
    AROS_APPLE_SIMD_STATE_SIZE, "Apple SIMD context size");

/* Memory is not privilege-separated before the MMU task policy exists. */
#define cpumode_t __unused char
#define goSuper() 0
#define goUser()
#define goBack(mode)

/* A refused call comes back with an error code in x0. */
#define krnSysCall(number)                                                \
    do {                                                                  \
        __asm__ volatile("svc %0" ::                                     \
            "i"(AROS_APPLE_RUNTIME_SVC_KERNEL_BASE + (number))           \
            : "x0", "memory", "cc");                                     \
    } while (0)

/* The same with two arguments, in x0 and x1. */
#define krnSysCall2(number, arg1, arg2)                                   \
    do {                                                                  \
        register uint64_t __sc_x0 __asm__("x0") =                         \
            (uint64_t)(uintptr_t)(arg1);                                  \
        register uint64_t __sc_x1 __asm__("x1") = (uint64_t)(arg2);       \
        __asm__ volatile("svc %2" : "+r"(__sc_x0), "+r"(__sc_x1) :        \
            "i"(AROS_APPLE_RUNTIME_SVC_KERNEL_BASE + (number))           \
            : "memory", "cc");                                           \
    } while (0)

/* Where the trap handler finds them (rom/kernel/kernel_intr.c). */
#define KRNSYSCALL_ARG1(regs) ((regs)->x[0])
#define KRNSYSCALL_ARG2(regs) ((regs)->x[1])

struct Task;
/* Copy the frame into the task's saved context; 0 when it has none. */
int cpu_SaveContext(regs_t *regs, struct Task *task);
/* The task's exception has returned (svc #TASK_EXCEPTION_RETURN_SVC, the
 * frame in x0): put the context it ran over back in place of the call's
 * frame. 0 refuses a frame that is not the task's. */
#define TASK_EXCEPTION_RETURN_SVC 0xa508
int cpu_TaskExceptionReturn(regs_t *regs);
uint64_t cpu_RequiredCurrentTaskMasks(void);
void cpu_ApplyTaskMasks(uint64_t *spsr, int nesting);
void cpu_ApplyCurrentTaskMasks(uint64_t *spsr);

#endif /* AROS_AARCH64_APPLE_KERNEL_CPU_H */
