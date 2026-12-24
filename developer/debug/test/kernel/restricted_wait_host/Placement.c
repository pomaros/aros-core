/* Licensed under the AROS Public License (APL) Version 1.1. */
#include <stdio.h>
#include <string.h>
#include <aros/kernel.h>
#include <aros/apple/placement.h>
#include <aros/apple/wakeroute.h>
#include "../../../../../arch/aarch64-apple/kernel/rxbatch.h"
#include <proto/exec.h>
#include <proto/kernel.h>

APTR KernelBase;

#define READ(field) __atomic_load_n(&control->field, __ATOMIC_RELAXED)

static int rx_batch(int argc, char **argv)
{
    static const char *names[]={"off","batch","leaf","burst",NULL,"gap",NULL,"pace",
        NULL,NULL,NULL,NULL,NULL,NULL,NULL,"publish"};
    unsigned mode=0;
    if (argc==3)
        while (mode<=AROS_RX_MASK && (!names[mode] || strcmp(argv[2],names[mode]))) ++mode;
    if (argc>3 || mode>AROS_RX_MASK) {
        puts("Usage: Placement rx [off|batch|leaf|burst|gap|pace|publish]");
        return 10;
    }
    intptr_t address=KrnGetSystemAttr(AROS_APPLE_KATTR_RX_BATCH);
    struct AROSAppleRXBatch *control=(struct AROSAppleRXBatch *)address;
    if (!address || address==-1 || control->version!=AROS_RX_BATCH_VERSION ||
        control->size!=sizeof(*control)) {
        puts("RX batching unavailable");
        return 20;
    }
    uint32_t policy=READ(policy);
    if (argc==3) {
        uint32_t next=((policy&~AROS_RX_MASK)+AROS_RX_MASK+1U)|mode;
        if (!__atomic_compare_exchange_n(&control->policy,&policy,next,0,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
            puts("Concurrent RX change");
            return 10;
        }
        policy=next;
    }
    uint32_t online=(uint32_t)KrnGetSystemAttr(AROS_APPLE_KATTR_ONLINE_MASK);
    uint64_t ranges=__atomic_load_n(&control->ranges, __ATOMIC_ACQUIRE);
    if (!names[policy&AROS_RX_MASK]) return 20;
    printf("RX3 mode=%s epoch=%u online=0x%x ranges=%llu pages=%llu stops=%llu "
           "elapsed_us=%llu failures=%llu gaps=%llu\n",
           names[policy&AROS_RX_MASK],(unsigned)(policy>>4),(unsigned)online,
           (unsigned long long)ranges,(unsigned long long)READ(pages),
           (unsigned long long)READ(rendezvous),(unsigned long long)READ(elapsed_us),
           (unsigned long long)READ(failures),(unsigned long long)READ(gaps));
    return READ(policy)==policy && READ(ranges)==ranges ? 0 : 10;
}

static int route(int argc, char **argv)
{
    static const char *names[]={"off","observe","idle","spread"};
    unsigned mode=0;
    if (argc==3)
        while (mode<4 && strcmp(argv[2],names[mode])) ++mode;
    if (argc>3 || mode==4) {
        puts("Usage: Placement route [off|observe|idle|spread]");
        return 10;
    }
    intptr_t address=KrnGetSystemAttr(AROS_APPLE_KATTR_WAKE_ROUTE);
    struct AROSAppleWakeRoute *control=(struct AROSAppleWakeRoute *)address;
    if (!address || address==-1 || control->version!=AROS_WAKE_ROUTE_VERSION ||
        control->size!=sizeof(*control)) {
        puts("Wake routing unavailable");
        return 20;
    }
    uint32_t policy=READ(policy);
    if (argc==3) {
        uint32_t next=((policy&~AROS_ROUTE_MASK)+4U)|mode;
        if (!__atomic_compare_exchange_n(&control->policy,&policy,next,0,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
            puts("Concurrent routing change");
            return 10;
        }
        policy=next;
    }
    uint32_t online=(uint32_t)KrnGetSystemAttr(AROS_APPLE_KATTR_ONLINE_MASK);
    printf("ROUTE1 mode=%s epoch=%u online=0x%x busy_to_idle=%llu no_idle=%llu single=%llu",
           names[policy&AROS_ROUTE_MASK],(unsigned)(policy>>2),(unsigned)online,
           (unsigned long long)READ(busy_to_idle),(unsigned long long)READ(no_idle),
           (unsigned long long)READ(single));
    for (unsigned i=0;i<32;++i) {
        uint64_t first=READ(first[i]), chosen=READ(chosen[i]);
        if (first || chosen || (online&(1U<<i)))
            printf(" cpu%u=%llu/%llu",i,(unsigned long long)first,(unsigned long long)chosen);
    }
    puts("");
    return READ(policy)==policy ? 0 : 10;
}

int main(int argc, char **argv)
{
    static const char *names[] = {"off", "observe", "pair"};
    unsigned mode=0;
    KernelBase=OpenResource((CONST_STRPTR)"kernel.resource");
    if (!KernelBase) return 20;
    if (argc>=2 && !strcmp(argv[1],"rx")) return rx_batch(argc,argv);
    if (argc>=2 && !strcmp(argv[1],"route")) return route(argc,argv);
    if (argc==2)
        while (mode<3 && strcmp(argv[1],names[mode])) ++mode;
    if (argc>2 || mode==3) {
        puts("Usage: Placement [off|observe|pair]");
        return 10;
    }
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
