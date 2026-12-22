/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 * SMP adapter for the Apple guest scheduler. */
#ifndef APPLE_EXEC_PLATFORM_SMP_H
#define APPLE_EXEC_PLATFORM_SMP_H
#ifndef __AROSEXEC_SMP__
#error "The Apple SMP Exec adapter requires an SMP Exec build"
#endif
#include <aros/apple/runtime.h>
#include "tls.h"
#include "smp_api.h"
#include "../../aarch64-native/exec/exec_platform.h"
/* VM IPIs arrive as IRQs, native timer ticks as FIQs. Exclude both locally.
 * Nothing that blocks or switches may occur before the matching restore. */
#undef EXEC_IRQFIQ_DISABLE
#undef EXEC_IRQFIQ_RESTORE
#define EXEC_IRQFIQ_DISABLE() AROSAppleExecSMPAPIGet()->irq_save()
#define EXEC_IRQFIQ_RESTORE(mask) AROSAppleExecSMPAPIGet()->irq_restore(mask)
#undef EXEC_SPINLOCK_INIT
#undef EXEC_SPINLOCK_LOCK
#undef EXEC_SPINLOCK_UNLOCK
#define EXEC_SPINLOCK_INIT(lock) AROSAppleExecSMPAPIGet()->spin_init(lock)
#define EXEC_SPINLOCK_LOCK(lock,hook,mode) AROSAppleExecSMPAPIGet()->spin_lock(lock,hook,mode)
#define EXEC_SPINLOCK_UNLOCK(lock) AROSAppleExecSMPAPIGet()->spin_unlock(lock)
/* A task that removed itself is freed by the service task once the kernel
 * has left its stack (TS_INVALID, rom/kernel/kernel_intr.c). task.resource
 * is told from there, so its stop hooks see a task that runs nowhere. */
#define EXEC_SELF_EXIT_HANDOFF 1
/* RemTask of another task: it is off every run list. Wait until no CPU
 * still holds it as the task it last ran before its memory is released. */
#define EXEC_EXTERNAL_EXIT_FENCE(task) \
    AROSAppleExecSMPAPIGet()->external_exit_fence(task)
#define EXEC_WAKE_ROUTE(first,iet) \
    AROSAppleExecSMPAPIGet()->wake_route(first,(iet)->iet_CpuAffinity,(iet)->iet_CpuNumber)
/* An excluded owner must save the context before an idle destination
 * can take the task. The scheduler offers it once it is ready. */
#define EXEC_AFFINITY_RESCHEDULE(owner,mask) do { \
    unsigned owner_cpu = (unsigned)(owner); \
    if (owner_cpu < 32) { \
        uint32_t owner_mask = 1U << owner_cpu; \
        KrnScheduleCPU(&owner_mask); \
    } \
} while (0)
/* Signal() asks no halted CPU to wake a task. */
#define EXEC_CPU_ONLINE(cpu) \
    ((AROSAppleExecSMPAPIGet()->online_mask() >> (cpu)) & 1U)
#endif
