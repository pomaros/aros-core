/* Licensed under the AROS Public License (APL) Version 1.1. */
#ifndef AROS_APPLE_PLACEMENT_H
#define AROS_APPLE_PLACEMENT_H
#include <stdint.h>

#define AROS_APPLE_KATTR_PLACEMENT UINT32_C(0x83f10018)
#define AROS_PLACEMENT_VERSION 1
#define AROS_PLACE_OFF 0
#define AROS_PLACE_OBSERVE 1
#define AROS_PLACE_PAIR 2
#define AROS_PLACE_MASK 3

/* One diagnostic controller. The low two bits select the mode. Advance
 * the high bits on each change to invalidate old samples. Read cumulative
 * counters atomically and take deltas, never zero them during a run. */
struct AROSApplePlacement {
    uint32_t version, size;
    uint32_t policy;
    uint64_t samples, long_runs, candidates, offers, landed, missed;
};
#endif
