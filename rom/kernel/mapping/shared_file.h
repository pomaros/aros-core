/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#ifndef AROS_KERNEL_MAPPING_SHARED_FILE_H
#define AROS_KERNEL_MAPPING_SHARED_FILE_H
#include "file_pager.h"

/* One registry per retained file identity. All views use this registry for
 * faults and releases. Addresses, file offsets and extents stay immutable
 * until unbind. The platform owns the records and the mapping lock. */
struct KrnSharedView {
    struct KrnMappingObject *mapping;
    struct KrnSharedView *next;
};
struct KrnSharedFreeze {
    struct KrnMappingRequest request;
    unsigned previous;
    unsigned char *resident;
};
struct KrnSharedFile {
    struct KrnFilePager pager;
    struct KrnSharedView *views;
    struct KrnSharedFreeze *frozen;
    size_t count;
    uint64_t generation, offset;
    size_t length;
    uint64_t write_offset;
    size_t requested;
    const unsigned char *source;
};

int KrnSharedBind(struct KrnSharedFile *, struct KrnSharedView *, struct KrnMappingObject *);
int KrnSharedUnbind(struct KrnSharedFile *, struct KrnSharedView *);
int KrnSharedFault(struct KrnSharedFile *, struct KrnSharedView *, uintptr_t address,
    unsigned access, int may_block, struct KrnMappingRequest *,
    const struct KrnMappingOps *, enum KrnMappingFaultResult *);
/* Freeze every resident alias, including clean aliases which could otherwise
 * acquire write permission during writeback. Caller-owned storage must stay
 * pinned. Exclude handler-side mutation until Thaw. A busy load or exhausted
 * capacity refuses admission before any PTE changes. Returns a nonzero
 * file-scoped completion ticket or zero on failure. No I/O under this lock. */
uint64_t KrnSharedFreezeRange(struct KrnSharedFile *, uint64_t offset, size_t length,
    struct KrnSharedFreeze *, size_t capacity, const struct KrnMappingOps *);
/* durable is true only after successful writeback and the medium barrier.
 * Ordinary short writes and failed sync preserve previously dirty state. */
int KrnSharedThaw(struct KrnSharedFile *, uint64_t ticket, int durable, int error);
/* The serialized handler stages ordinary writes in a pinned, immutable
 * buffer before admission. resolve returns the stable, writable, nonfaulting
 * kernel alias of a physical frame. It must not allocate, block or enter DOS.
 * A zero ticket refuses admission before the handler changes the file.
 * Drop the mapping lock during I/O. Complete under the lock before replying
 * to DOS, including on error (accepted = 0). Preserve the source until then.
 * A fault refused while this lease is active must retry after completion. */
typedef unsigned char *(*KrnSharedResolve)(void *context, uintptr_t physical);
uint64_t KrnSharedBeginWrite(struct KrnSharedFile *, uint64_t offset,
    const void *source, size_t requested, struct KrnSharedFreeze *, size_t capacity,
    const struct KrnMappingOps *, KrnSharedResolve resolve);
int KrnSharedEndWrite(struct KrnSharedFile *, uint64_t ticket, size_t accepted);
/* Only the last alias transfers physical ownership to the caller. */
int KrnSharedReleasePage(struct KrnSharedFile *, struct KrnSharedView *,
    size_t page, const struct KrnMappingOps *, uintptr_t *released);
#endif
