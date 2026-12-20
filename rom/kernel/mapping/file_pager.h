/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#ifndef AROS_KERNEL_MAPPING_FILE_PAGER_H
#define AROS_KERNEL_MAPPING_FILE_PAGER_H
#include "domain.h"
#include "mapping.h"
#include "pager.h"

/* One instance per retained file identity on a mount. Only faults touching
 * an absent page need slots. The platform supplies zeroed resident storage
 * before registering the file, and one mapping pin per attached view.
 * Use the pin as the mapping owner. The backing outlives every view.
 * Admission, take, invalidation, completion and retirement share the mapping
 * lock. No allocator, filesystem or scheduler callback runs under it. */
struct KrnFilePagerSlot {
    struct KrnMappingDomainPin io;
    struct KrnMappingRequest request;
    uint64_t serial;
    unsigned state, stale;
};
struct KrnFilePager {
    struct KrnFilePagerSlot *slots;
    size_t count;
    uint64_t last, length;
};
struct KrnFilePagerJob {
    const struct KrnFilePager *owner;
    size_t slot, page_size;
    uint64_t serial, offset, length;
};

enum KrnFilePublication {
    KFILE_INVALID, KFILE_INSTALLED, KFILE_RETRY, KFILE_FAILED, KFILE_CLOSED
};

/* Return zero for backpressure. In that case the fault did not consume
 * a generation or install a waiter. Platform code must arrange a retry on
 * slot availability outside the exception stack. */
int KrnFilePagerFault(struct KrnFilePager *, struct KrnMappingDomainPin *,
    struct KrnMappingObject *, uintptr_t, unsigned access, int may_block,
    struct KrnMappingRequest *, const struct KrnMappingOps *,
    enum KrnMappingFaultResult *);
int KrnFilePagerTake(struct KrnFilePager *, struct KrnFilePagerJob *);

/* In handler serialization order, before acknowledging a write or truncate.
 * Invalidates only in-flight reads. The resident-page cache must independently
 * merge short writes and quiesce aliases before changing existing PTEs. */
void KrnFilePagerChanged(struct KrnFilePager *, uint64_t offset,
    uint64_t bytes, uint64_t new_length);

/* At the start of a mutation, cancel overlapping publications including
 * pending requests. They could otherwise finish an EOF decision before
 * the handler publishes the new length, without ever issuing a read. */
void KrnFilePagerInvalidate(struct KrnFilePager *, uint64_t offset, uint64_t bytes);

/* The worker alone calls Fill, outside the mapping lock. Its read_at must
 * submit positioned reads through the filesystem handler on the retained
 * handle. Never pass a client address as the page alias. */
enum KrnPagerResult KrnFilePagerFill(const struct KrnFilePagerJob *,
    const struct KrnPagerOps *, struct KrnPagerPage *);

/* Finish transfers page ownership only for INSTALLED. Release any discarded
 * page outside the lock, then retire exactly once. Keep the handler, worker,
 * backing, queue and mapping pinned until retirement. Drain even after close. */
enum KrnFilePublication KrnFilePagerFinish(struct KrnFilePager *,
    const struct KrnFilePagerJob *, enum KrnPagerResult, uintptr_t physical,
    const struct KrnMappingOps *);
int KrnFilePagerRetire(struct KrnFilePager *, const struct KrnFilePagerJob *);
#endif
