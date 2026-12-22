/* Licensed under the AROS Public License (APL) Version 1.1. */
#ifndef AROS_APPLE_WAKE_ROUTE_H
#define AROS_APPLE_WAKE_ROUTE_H
#include <stdint.h>

#define AROS_APPLE_KATTR_WAKE_ROUTE UINT32_C(0x83f10019)
#define AROS_APPLE_KATTR_ONLINE_MASK UINT32_C(0x83f1001a)
#define AROS_WAKE_ROUTE_VERSION 1
#define AROS_ROUTE_OFF 0
#define AROS_ROUTE_OBSERVE 1
#define AROS_ROUTE_IDLE 2
#define AROS_ROUTE_SPREAD 3
#define AROS_ROUTE_MASK 3

/* Cumulative counts of routing decisions, not IPI deliveries or dispatches.
 * Per-CPU counts refer to the destination of the Signal callback. */
struct AROSAppleWakeRoute {
    uint32_t version, size, policy;
    uint64_t first[32], chosen[32], busy_to_idle, no_idle, single;
};
#endif
