/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: KrnGetCPUAttr() - Apple kernel.
 */

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>
#include "cpu_monitor.h"
#include <proto/kernel.h>

AROS_LH2(intptr_t, KrnGetCPUAttr,
    AROS_LHA(uint32_t, id, D0),
    AROS_LHA(uint32_t, cpu, D1),
    struct KernelBase *, KernelBase, 71, Kernel)
{
    AROS_LIBFUNC_INIT

    const struct AROSCPUTopology *topology = AROSCPUMonitorTopology();

    if (cpu >= KrnGetCPUCount() || cpu >= topology->count)
        return -1;

    switch (id)
    {
    case KATTR_CPUHardwareID:
        return (intptr_t)(topology->cpu[cpu].affinity & AROS_CPU_AFFINITY_MASK);

    case KATTR_CPUCapacity:
        return (intptr_t)AROSCPUCapacity(cpu);
    }

    return -1;

    AROS_LIBFUNC_EXIT
}
