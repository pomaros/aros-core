/* Copyright (C) 2026 John KNIPPER */
/* Licensed under the AROS Public License (APL) Version 1.1. */
#ifndef AROS_APPLE_RX_BATCH_H
#define AROS_APPLE_RX_BATCH_H
#include <stdint.h>

#define AROS_APPLE_KATTR_RX_BATCH UINT32_C(0x83f1001b)
#define AROS_RX_BATCH_VERSION 1
#define AROS_RX_BATCH_PAGES 16U

/* Bit zero selects batching. Higher bits identify the controller epoch.
 * Counters are cumulative across switches. Elapsed time includes preemption. */
struct AROSAppleRXBatch {
    uint32_t version, size, policy;
    uint64_t ranges, pages, rendezvous, elapsed_us, failures;
};
#endif
