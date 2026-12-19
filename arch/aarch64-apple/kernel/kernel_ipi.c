/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 *
 * Desc: Requests and calls between CPUs on the Apple platform.
 *
 * The requests, the hook calls and their queues are the shared ones in
 * rom/kernel/kernel_ipicall.c. Here is only how a CPU is interrupted
 * (the platform's own IPI transport, smp.c) and what it does with the
 * requests it finds.
 */
#include <aros/config.h>
#include <aros/kernel.h>
#include <aros/libcall.h>
#include <aros/types/spinlock_s.h>

#include <exec/lists.h>
#include <exec/tasks.h>
#include <proto/exec.h>

#include <kernel_base.h>

/* exec_platform.h ahead of etask.h: the CPU's own state needs no atomics. */
#define AROS_NO_ATOMIC_OPERATIONS
#include <exec_platform.h>

#include "etask.h"

#include "kernel_cpu.h"
#include "kernel_intern.h"
#include "kernel_scheduler.h"
#include "smp.h"

#if defined(__AROSEXEC_SMP__)

#include "kernel_ipi.h"

void core_IPIInit(void)
{
    krnIPICallInit(KRN_IPICALL_MAXCPUS);
}

/* The IPI is an IRQ under the virtual GIC and an FIQ on Apple hardware:
 * with either one masked this CPU may be unable to take it. A sender that
 * has to wait then runs its own calls itself. */
BOOL krnIPIPortCanServe(void)
{
    uint64_t daif;

    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    return (IDNESTCOUNT_GET >= 0) || (daif & UINT64_C(0xc0)) != 0;
}

/* Interrupt one CPU for the requests that have just become pending. An idle
 * CPU that still watches its word is told through it: it enters the kernel
 * by itself and finds the requests there (cpu_IdleKicked). */
void krnIPIPortRaise(ULONG cpu, ULONG bits)
{
    if (cpu_IdleKick(cpu))
        return;
    AROSAppleSMPSendIPI(bits & 0x0fffffffU, 0, 1U << cpu);
}

static void run_calls(void)
{
    /* No task switch while the hooks run: a Reschedule() in a hook only
     * marks the switch as pending. It is carried out on the way out of the
     * interrupt, or at the next one for a task that ran the calls itself. */
    EXEC_BLOCK_DISPATCH_INC;
    krnIPICallDrain();
    EXEC_BLOCK_DISPATCH_DEC;
}

/* A sender runs the calls queued for its own CPU, at either exception
 * level. The hooks use Disable() and Enable(); counted as one more level,
 * their last Enable() leaves the masks to this function. */
void krnIPIPortServe(void)
{
    ULONG flags = krnIPIPortIntrDisable();

    IDNESTCOUNT_INC;
    run_calls();
    IDNESTCOUNT_DEC;
    krnIPIPortIntrRestore(flags);
}

void core_SendIPI(ULONG msg, uint32_t mask)
{
    unsigned cpu;

    mask &= AROSAppleSMPOnlineMask();
    for (cpu = 0; cpu < KRN_IPICALL_MAXCPUS; cpu++)
        if (mask & (1U << cpu))
            krnIPIPost(cpu, msg);
}

void core_CancelCallIPIs(APTR hookEntry, IPTR matchArg)
{
    krnIPICallCancel(hookEntry, matchArg);
}

APTR core_TryClaimCallIPI(int cpu)
{
    if (cpu < 0 || cpu >= KRN_IPICALL_MAXCPUS || !(AROSAppleSMPOnlineMask() & (1U << cpu)))
        return NULL;
    return krnIPICallReserve(cpu);
}

void core_CommitCallIPI(APTR claim, int cpu, struct Hook *hook, int nargs, IPTR *args)
{
    krnIPICallCommit(claim, cpu, hook, nargs, args);
}

void core_AbortCallIPI(APTR claim)
{
    krnIPICallUnreserve(claim);
}

int core_DoCallIPI(struct Hook *hook, void *cpu_mask, int async,
                   int nargs, IPTR *args, APTR _KB)
{
    uint32_t online = AROSAppleSMPOnlineMask();
    ULONG mask;

    (void)_KB;

    if (!hook || !cpu_mask || nargs < 0 || nargs > IPI_CALL_HOOK_MAX_ARGS)
        return 0;

    /* The two sentinels are not buffers. */
    if ((IPTR)cpu_mask == TASKAFFINITY_ANY)
        mask = online;
    else if ((IPTR)cpu_mask == TASKAFFINITY_ALL_BUT_SELF)
        mask = online & ~(1U << GetCPUNumber());
    else
        mask = *(uint32_t *)cpu_mask & online;

    krnIPICall(hook, &mask, 1, async ? TRUE : FALSE, nargs, args);

    return 1;
}

void handle_ipi(uint32_t ipi, uint32_t ipi_data)
{
    uint32_t ipi_msg = ipi & 0x0fffffffU;

    (void)ipi_data;

    /* What was posted for this CPU. Taking it here means that a request
     * posted from now on interrupts again. */
    ipi_msg |= krnIPIAck(~(ULONG)0);

    if (ipi_msg & IPI_SCHEDULE)
    {
        /* Flag for reschedule, and expire the quantum: core_Schedule()
         * keeps the running task while its quantum is unused. */
        FLAG_SCHEDQUANTUM_SET;
        FLAG_SCHEDSWITCH_SET;
    }
    if (ipi_msg & IPI_CALL_HOOK)
        run_calls();
}

#endif /* __AROSEXEC_SMP__ */
