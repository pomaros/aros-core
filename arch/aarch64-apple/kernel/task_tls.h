/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1
 */
#ifndef AROS_APPLE_TASK_TLS_H
#define AROS_APPLE_TASK_TLS_H

#include <stddef.h>
#include <stdint.h>
#include <aros/aarch64/cpucontext.h>
#include <aros/aarch64/native_tls.h>
#include <aros/apple/runtime.h>

/* et_RegFrame names registers at offset zero. The old alignment gap,
 * keeping the public 280-byte prefix, SIMD offset 288,
 * holds the task's TLS anchor: TPIDR_EL0 is its address for the task's
 * whole life, set on every dispatch, so compiled TLS descriptor code may
 * keep the thread pointer in a register across accesses and calls. The
 * word itself belongs to the TLS runtime (dos.library), which stores its
 * control block there on the task's first TLS access. Every task context
 * comes from KrnCreateContext, including non-pthreads. */
struct AROSAppleTaskContext {
    struct ExceptionContext registers;
    uint64_t tls_anchor;
};

_Static_assert(offsetof(struct AROSAppleTaskContext, registers) == 0,
    "public task context prefix");
_Static_assert(sizeof(struct ExceptionContext) == 280,
    "public AArch64 context is unchanged");
_Static_assert(offsetof(struct AROSAppleTaskContext, tls_anchor) == 280,
    "TLS anchor uses the old alignment gap");
_Static_assert(sizeof(struct AROSAppleTaskContext) ==
    AROS_APPLE_DISPATCH_SIMD_OFFSET, "private state precedes SIMD");

/* Kernel-owned execution metadata follows the unchanged SIMD block. */
struct AROSAppleTaskExecution {
    uint64_t root;
    uint64_t user_tls;
    void *domain;
    /* Scheduler/task-lock protected. Never acquire the domain coordinator
     * while holding that lock. PARKED acknowledges a completed context save. */
    uint64_t park_flags;
};
#define AROS_TASK_PARK_WAIT UINT64_C(1)
#define AROS_TASK_PARKED UINT64_C(2)
#define AROS_TASK_PARK_SUSPEND UINT64_C(4)
#define AROS_TASK_PARK_REASONS (AROS_TASK_PARK_WAIT|AROS_TASK_PARK_SUSPEND)
_Static_assert(816 + sizeof(struct AROSAppleTaskExecution) ==
    AROS_APPLE_DISPATCH_CONTEXT_SIZE, "owned execution metadata allocation");
static inline struct AROSAppleTaskExecution *AROSAppleTaskExecution(
    struct ExceptionContext *context)
{
    return (void *)((unsigned char *)context + 816);
}

/*
 * Exec reaches its per-CPU scheduler state in several instructions: the CPU
 * anchor, the Exec block, then the field. A task interrupted between them
 * holds the address of that CPU's block in a register; dispatched on another
 * CPU it would complete the access there: FindTask() answers with another
 * task, Forbid() raises the count of the CPU it left. So a saved context
 * that may be inside such an access names the one CPU that may resume it,
 * as index + 1 in the top byte of the kernel-owned context flags. A context
 * saved at a system call, or in a restricted domain (which runs no Exec
 * code), names none and resumes anywhere its affinity allows.
 */
#define AROS_TASK_RESUME_CPU_SHIFT 24
#define AROS_TASK_RESUME_CPU_MASK UINT32_C(0xff000000)
static inline void AROSAppleTaskResumeCPUSet(struct ExceptionContext *context,
    int cpu)
{
    context->Flags = (context->Flags & ~AROS_TASK_RESUME_CPU_MASK) |
        ((uint32_t)(cpu + 1) << AROS_TASK_RESUME_CPU_SHIFT);
}
/* -1 when the context resumes on any CPU. */
static inline int AROSAppleTaskResumeCPU(const struct ExceptionContext *context)
{
    return (int)((context->Flags & AROS_TASK_RESUME_CPU_MASK) >>
        AROS_TASK_RESUME_CPU_SHIFT) - 1;
}

/*
 * A task exception runs on the task's own stack, below the context it
 * interrupted, and returns to that context (kernel_cpu.c). When that context
 * names a CPU, the task stays on it until the exception has returned: every
 * context saved meanwhile names it too, even one saved at a system call.
 * The CPU is held as index + 1 in bits 16-23 of the kernel-owned flags.
 */
#define AROS_TASK_EXCEPT_CPU_SHIFT 16
#define AROS_TASK_EXCEPT_CPU_MASK UINT32_C(0x00ff0000)
static inline void AROSAppleTaskExceptCPUSet(struct ExceptionContext *context,
    int cpu)
{
    context->Flags = (context->Flags & ~AROS_TASK_EXCEPT_CPU_MASK) |
        ((uint32_t)(cpu + 1) << AROS_TASK_EXCEPT_CPU_SHIFT);
}
/* -1 when no exception holds the task on a CPU. */
static inline int AROSAppleTaskExceptCPU(const struct ExceptionContext *context)
{
    return (int)((context->Flags & AROS_TASK_EXCEPT_CPU_MASK) >>
        AROS_TASK_EXCEPT_CPU_SHIFT) - 1;
}

static inline void AROSAppleTaskTLSInit(struct ExceptionContext *context)
{
    ((struct AROSAppleTaskContext *)context)->tls_anchor = 0;
    *AROSAppleTaskExecution(context) = (struct AROSAppleTaskExecution){0};
}

static inline void AROSAppleTaskTLSRestore(struct ExceptionContext *context)
{
    AROSAArch64WriteTaskPointer(
        (uint64_t)(uintptr_t)&((struct AROSAppleTaskContext *)context)->tls_anchor);
}

#endif
