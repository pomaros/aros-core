/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 * What this platform supplies for rom/kernel/kernel_ipicall.c. */
#ifndef APPLE_KERNEL_IPIPORT_H
#define APPLE_KERNEL_IPIPORT_H
#include <aros/config.h>
#if defined(__AROSEXEC_SMP__)
#include <exec/types.h>
#include "kernel_cpu.h"
#include "smp.h"

#define KRN_IPICALL
#define KRN_IPICALL_MAXCPUS     AROS_APPLE_SMP_MAX_CPUS
/* The queues are set up before Exec's allocator can be used. */
#define KRN_IPICALL_STATIC
/* IPI_CALL_HOOK (kernel_ipi.h): the IPI_* messages are the request bits. */
#define KRN_IPIF_CALL           0x040

void krnIPIPortRaise(ULONG cpu, ULONG bits);
BOOL krnIPIPortCanServe(void);
void krnIPIPortServe(void);

#define krnIPIPortThisCPU()     ((ULONG)GetCPUNumber())
#define krnIPIPortPause()       __asm__ volatile("yield" ::: "memory")

/* The plain masks, at either exception level (trusted EL0 owns DAIF). Not
 * the counted exclusion of AROSAppleRuntimeIRQSave: a sender that waits
 * makes system calls, which that exclusion refuses. */
static inline ULONG krnIPIPortIntrDisable(void)
{
    unsigned long daif;

    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #3" : "=r"(daif) :: "memory");
    return (ULONG)daif;
}
static inline void krnIPIPortIntrRestore(ULONG flags)
{
    if (!(flags & 0x80))
        __asm__ volatile("msr daifclr, #2" ::: "memory");
    if (!(flags & 0x40))
        __asm__ volatile("msr daifclr, #1" ::: "memory");
}
#endif /* __AROSEXEC_SMP__ */
#endif
