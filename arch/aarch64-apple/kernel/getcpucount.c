/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include <aros/libcall.h>
#include <kernel_base.h>
#include "smp.h"
AROS_LH0(cpuid_t, KrnGetCPUCount, struct KernelBase *, KernelBase, 40, Kernel)
{
 AROS_LIBFUNC_INIT
 /* CPUs are numbered 0 to the result - 1: one that halted leaves a hole,
  * it does not hide the last ones from a loop over them. */
 return 32 - __builtin_clz(AROSAppleSMPOnlineMask() | 1U);
 AROS_LIBFUNC_EXIT
}
