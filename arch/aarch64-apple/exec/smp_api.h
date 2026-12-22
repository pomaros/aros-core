/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 * Private kernel/Exec bridge for separately linked boot modules. */
#ifndef APPLE_EXEC_SMP_API_H
#define APPLE_EXEC_SMP_API_H
#include <exec/types.h>
#include <aros/types/spinlock_s.h>
#include <utility/hooks.h>
#include <stdint.h>
#include <aros/apple/runtime_local.h>
struct Task;
#define AROS_APPLE_EXEC_SMP_API_VERSION 9
struct AROSAppleExecSMPAPI {
    uint32_t version, bytes;
    uint64_t (*irq_save)(void);
    void (*irq_restore)(uint64_t);
    void (*spin_init)(spinlock_t *);
    spinlock_t *(*spin_lock)(spinlock_t *, struct Hook *, ULONG);
    void (*spin_unlock)(spinlock_t *);
    /* The run lists change in kernel context only (kernel_scheduler.c). */
    void (*resched_task)(struct Task *, ULONG);
    void (*rem_switch)(void);
    /* Hook calls on other CPUs (rom/kernel/kernel_ipicall.c). */
    int (*do_call_ipi)(struct Hook *, void *, int, int, IPTR *, APTR);
    void (*cancel_call_ipis)(APTR, IPTR);
    /* One call in two steps, for a sender that may not wait. */
    APTR (*try_claim_call_ipi)(int);
    void (*commit_call_ipi)(APTR, int, struct Hook *, int, IPTR *);
    void (*abort_call_ipi)(APTR);
    int (*external_exit_fence)(void *);
    /* The CPUs that run; one that halted on a kernel fault has left. */
    uint32_t (*online_mask)(void);
    int (*wake_route)(int first, const void *affinity, int last);
};
extern const struct AROSAppleExecSMPAPI AROSAppleExecSMPAPI;
static inline int AROSAppleExecSMPAPIValid(const struct AROSAppleExecSMPAPI *table)
{
    return table && table->version==AROS_APPLE_EXEC_SMP_API_VERSION &&
        table->bytes==sizeof(*table) && table->resched_task &&
        table->rem_switch && table->do_call_ipi && table->try_claim_call_ipi &&
        table->commit_call_ipi && table->abort_call_ipi && table->external_exit_fence &&
        table->online_mask && table->wake_route;
}
static inline const struct AROSAppleExecSMPAPI *AROSAppleExecSMPAPIGet(void)
{
    struct AROSAppleRuntimeLocal *local;
    __asm__ volatile("mrs %0,tpidrro_el0":"=r"(local));
    const struct AROSAppleExecSMPAPI *table=local ? local->exec_smp_api : NULL;
    if(!AROSAppleExecSMPAPIValid(table)) __builtin_trap();
    return table;
}
#endif
