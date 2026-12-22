/* Licensed under the AROS Public License (APL) Version 1.1.
 * Included by smp.c and the delayed Signal delivery fixture. */
#include <aros/apple/wakeroute.h>

struct AROSAppleWakeRoute AROSAppleWakeRouteControl = {
    .version = AROS_WAKE_ROUTE_VERSION, .size = sizeof(struct AROSAppleWakeRoute)
};

/* The sender cannot run the waiting task. Exec has already selected the
 * first eligible CPU. The Apple affinity bitmap is one 32-bit word.
 * Nothing here waits, allocates, changes affinity or reserves a CPU. */
static int api_wake_route(int first, const void *affinity, int last)
{
    /* Separate every M1 affinity set so interleaved streams do not
     * consume each other's turn. Larger machines may share a cursor. */
    static uint32_t tickets[256];
    struct AROSAppleWakeRoute *r=&AROSAppleWakeRouteControl;
    unsigned mode=__atomic_load_n(&r->policy,__ATOMIC_ACQUIRE)&AROS_ROUTE_MASK;
    if (mode==AROS_ROUTE_OFF || !affinity || (uintptr_t)affinity==TASKAFFINITY_ANY ||
        (uintptr_t)affinity==TASKAFFINITY_ALL_BUT_SELF || (unsigned)first>=32)
        return first;

    uint32_t allowed=*(const uint32_t *)affinity & AROSAppleSMPOnlineMask();
    if (!(allowed & (1U<<first))) return first;
    uint32_t idle=0;
    int chosen=first;
    if (!(allowed & (allowed-1))) {
        __atomic_fetch_add(&r->single,1,__ATOMIC_RELAXED);
    } else {
        for (uint32_t bits=allowed; bits; bits&=bits-1) {
            unsigned cpu=__builtin_ctz(bits);
            if (AROSCPUIdle(cpu)) idle|=1U<<cpu;
        }
        if (!idle)
            __atomic_fetch_add(&r->no_idle,1,__ATOMIC_RELAXED);
        else if (!(idle&(1U<<first)))
            __atomic_fetch_add(&r->busy_to_idle,1,__ATOMIC_RELAXED);

        if (mode==AROS_ROUTE_IDLE && idle) {
            chosen=(unsigned)last<32 && (idle&(1U<<last)) ? last : __builtin_ctz(idle);
        } else if (mode==AROS_ROUTE_SPREAD) {
            /* Rotate through eligible idle CPUs or, under full load, all
             * eligible CPUs. A sparse mask never biases toward a hole. */
            uint32_t pool=idle ? idle : allowed;
            unsigned n=__atomic_fetch_add(&tickets[allowed&255],1,__ATOMIC_RELAXED)%__builtin_popcount(pool);
            while (n) { pool&=pool-1; --n; }
            chosen=__builtin_ctz(pool);
        }
    }
    __atomic_fetch_add(&r->first[first],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&r->chosen[chosen],1,__ATOMIC_RELAXED);
    return chosen;
}
