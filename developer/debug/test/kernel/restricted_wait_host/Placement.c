/* Licensed under the AROS Public License (APL) Version 1.1. */
#include <stdio.h>
#include <string.h>
#include <aros/kernel.h>
#include <aros/apple/placement.h>
#include <proto/exec.h>
#include <proto/kernel.h>

APTR KernelBase;

#define READ(field) __atomic_load_n(&control->field, __ATOMIC_RELAXED)

int main(int argc, char **argv)
{
    static const char *names[] = {"off", "observe", "pair"};
    unsigned mode=0;
    if (argc==2)
        while (mode<3 && strcmp(argv[1],names[mode])) ++mode;
    if (argc>2 || mode==3) {
        puts("Usage: Placement [off|observe|pair]");
        return 10;
    }
    KernelBase=OpenResource((CONST_STRPTR)"kernel.resource");
    if (!KernelBase) return 20;
    intptr_t address=KrnGetSystemAttr(AROS_APPLE_KATTR_PLACEMENT);
    struct AROSApplePlacement *control=(struct AROSApplePlacement *)address;
    if (!address || address==-1 || control->version!=AROS_PLACEMENT_VERSION ||
        control->size!=sizeof(*control)) {
        puts("Placement control unavailable");
        return 20;
    }
    uint32_t policy=READ(policy);
    if (argc==2) {
        uint32_t next=((policy&~AROS_PLACE_MASK)+4U)|mode;
        if (!__atomic_compare_exchange_n(&control->policy,&policy,next,0,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
            puts("Concurrent policy change");
            return 10;
        }
        policy=next;
    }
    mode=policy&AROS_PLACE_MASK;
    printf("PLACEMENT1 mode=%s epoch=%u samples=%llu long=%llu candidates=%llu "
           "offers=%llu landed=%llu missed=%llu\n",
           mode<3 ? names[mode] : "invalid",(unsigned)(policy>>2),
           (unsigned long long)READ(samples),(unsigned long long)READ(long_runs),
           (unsigned long long)READ(candidates),(unsigned long long)READ(offers),
           (unsigned long long)READ(landed),(unsigned long long)READ(missed));
    return READ(policy)==policy ? 0 : 10;
}
