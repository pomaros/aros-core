/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: The last words of a machine that stopped.

    The kernel log leaves the machine through a service: a task that hands
    the log ring to a host. When a CPU halts with a lock held, or a lock is
    never released, that task no longer runs, and the report that says why
    stays in memory. So the service lends the kernel the function that moves
    the log, and the kernel calls it itself once the service is silent.

    KrnGetSystemAttr(AROS_APPLE_KATTR_RESCUE) answers the address of this
    record, or -1. The service sets data and pump, pump last, and clears pump
    before anything pump uses goes away. For every turn of its loop it takes
    the claim, stores the virtual counter in beat and gives the claim back
    before it waits. It must not touch the hardware without the claim.

    pump is called in supervisor mode with interrupts masked, on any CPU,
    possibly while the service task is stopped half way through its own turn.
    It does one bounded turn: no wait, no lock, no allocation, no call to a
    library. It must leave the hardware as a turn of the service would.
*/
#ifndef AROS_APPLE_RESCUE_H
#define AROS_APPLE_RESCUE_H

#include <stdint.h>

#define AROS_APPLE_KATTR_RESCUE UINT32_C(0x83f1001e)
#define AROS_APPLE_RESCUE_VERSION UINT32_C(1)

enum {
    AROS_APPLE_RESCUE_FREE,
    AROS_APPLE_RESCUE_SERVICE,          /* a turn of the service */
    AROS_APPLE_RESCUE_KERNEL            /* a turn of the kernel */
};

struct AROSAppleKernelRescue {
    uint32_t version;
    uint32_t size;
    void (*volatile pump)(void *data);
    void *volatile data;
    volatile uint64_t beat;             /* cntvct_el0 of the last turn */
    volatile uint32_t claim;
    volatile uint32_t rescues;          /* times the kernel took over */
};

/* The service's side of the claim. 0: the kernel has it, try again later. */
static inline int AROSAppleRescueServiceEnter(struct AROSAppleKernelRescue *r,
    uint64_t now)
{
    uint32_t expected = AROS_APPLE_RESCUE_FREE;

    if (!__atomic_compare_exchange_n(&r->claim, &expected,
            AROS_APPLE_RESCUE_SERVICE, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
    __atomic_store_n(&r->beat, now, __ATOMIC_RELAXED);
    return 1;
}

static inline void AROSAppleRescueServiceLeave(struct AROSAppleKernelRescue *r)
{
    uint32_t expected = AROS_APPLE_RESCUE_SERVICE;

    /* A claim the kernel took from a service it held for dead stays its. */
    __atomic_compare_exchange_n(&r->claim, &expected, AROS_APPLE_RESCUE_FREE,
        0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

#endif
