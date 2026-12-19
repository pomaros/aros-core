/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 *
 * Desc: Ask for the scheduler from a task or from kernel context.
 */
#include <aros/config.h>
#include <aros/kernel.h>
#include <aros/libcall.h>
#include <aros/apple/runtime.h>

#include <kernel_base.h>
#include <kernel_syscall.h>
#include "kernel_cpu.h"

#if defined(__AROSEXEC_SMP__)
#define AROS_NO_ATOMIC_OPERATIONS
#include <exec_platform.h>
#endif

#include <proto/kernel.h>

AROS_LH0(void, KrnSchedule,
    struct KernelBase *, KernelBase, 6, Kernel)
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    /* Kernel context makes no system call: the switch is left pending and
     * the interrupt exit that returns to a task carries it out. */
    if (AROSAppleRuntimeIsSuper()) {
        TLS_PTR_GET()->ScheduleFlags |= TLSSF_Switch;
        return;
    }
#endif
    krnSysCall(SC_SCHEDULE);

    AROS_LIBFUNC_EXIT
}
