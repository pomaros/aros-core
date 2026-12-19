/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <exec_intern.h>
#include <etask.h>
/* Pin a task that predates EXECF_CPUAffinity to the boot CPU. */
static BOOL boot_mask(struct Task *task, cpuid_t cpu)
{
    struct IntETask *iet;
    void *mask;
    if (!task || !(task->tc_Flags & TF_ETASK) || !(iet=GetIntETask(task)))
        return TRUE;
    if (iet->iet_CpuAffinity) return TRUE;
    if (!(mask=KrnAllocCPUMask())) return FALSE;
    KrnGetCPUMask(cpu,mask);
    iet->iet_CpuAffinity=mask;
    iet->iet_CpuNumber=cpu;
    return TRUE;
}
static int AppleExecSMPInit(struct ExecBase *SysBase)
{
    struct Task *task;
    cpuid_t cpu=KrnGetCPUNumber();
    BOOL ok;
    /* A NULL mask is invalid and matches no CPU once the flag is set, so
     * every task that exists gets one first. Coldstart children inherit
     * the boot CPU's; only explicit SMP workers may run on another CPU
     * until their subsystem has been qualified. One CPU runs at this
     * point, so Disable() is enough to walk the lists. */
    Disable();
    ok=boot_mask(GET_THIS_TASK,cpu);
    ForeachNode(&SysBase->TaskReady,task) ok=ok && boot_mask(task,cpu);
    ForeachNode(&SysBase->TaskWait,task) ok=ok && boot_mask(task,cpu);
    if (ok) PrivExecBase(SysBase)->IntFlags |= EXECF_CPUAffinity;
    Enable();
    return ok;
}
ADD2INITLIB(AppleExecSMPInit,-127)
