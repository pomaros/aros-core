/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#include "file_pager.h"

enum { FREE, PENDING, RUNNING, FINISHED };

static uint64_t position(const struct KrnFilePagerSlot *s)
{
    const struct KrnMappingObject *m = s->request.mapping;
    return m->offset + s->request.page * m->page_size;
}

int KrnFilePagerFault(struct KrnFilePager *q, struct KrnMappingDomainPin *pin,
    struct KrnMappingObject *m, uintptr_t address, unsigned access, int may_block,
    struct KrnMappingRequest *out, const struct KrnMappingOps *ops,
    enum KrnMappingFaultResult *result)
{
    if (!q || !q->slots || !pin || !pin->domain || pin->domain->closing ||
        pin->kind != KDOMAIN_MAPPING || !m || m->owner != pin || !m->page_size || !out || !result)
        return 0;
    struct KrnFilePagerSlot *slot = NULL;
    if (address >= m->start && address - m->start < m->length && may_block) {
        size_t index = (address - m->start) / m->page_size;
        struct KrnMappingPage *page = KrnMappingPageAt(m, index);
        if (page && page->state == KMAP_ABSENT) {
            for (size_t i = 0; i < q->count; ++i)
                if (q->slots[i].state == FREE) {
                    slot = &q->slots[i];
                    break;
                }
            if (!slot || q->last == UINT64_MAX ||
                !KrnMappingDomainBeginIo(pin, &slot->io, 0))
                return 0;
        }
    }
    *result = KrnMappingFault(m, address, access, may_block, out, ops);
    if (*result == KMAP_FAULT_QUEUE) {
        slot->request = *out;
        slot->serial = ++q->last;
        slot->state = PENDING;
    } else if (slot) {
        KrnMappingDomainRelease(&slot->io);
    }
    return 1;
}

int KrnFilePagerTake(struct KrnFilePager *q, struct KrnFilePagerJob *job)
{
    struct KrnFilePagerSlot *s = NULL;
    if (!q || !q->slots || !job) return 0;
    for (size_t i = 0; i < q->count; ++i)
        if (q->slots[i].state == PENDING && (!s || q->slots[i].serial < s->serial))
            s = &q->slots[i];
    if (!s) return 0;
    s->state = RUNNING;
    *job = (struct KrnFilePagerJob){q, (size_t)(s - q->slots),
        s->request.mapping->page_size, s->serial, position(s), q->length};
    return 1;
}

static void invalidate(struct KrnFilePager *q, uint64_t offset,
    uint64_t bytes, uint64_t new_length, int pending)
{
    if (!q || !q->slots) return;
    for (size_t i = 0; i < q->count; ++i) {
        struct KrnFilePagerSlot *s = &q->slots[i];
        if (s->state != RUNNING && !(pending && s->state == PENDING)) continue;
        uint64_t pos = position(s);
        /* A growth can also change the zero-filled tail. Subtraction keeps
         * both range checks valid at the last representable file offset. */
        if (new_length != q->length || (bytes && (pos < offset ?
            offset - pos < s->request.mapping->page_size : pos - offset < bytes)))
            s->stale = 1;
    }
    q->length = new_length;
}

void KrnFilePagerChanged(struct KrnFilePager *q, uint64_t offset,
    uint64_t bytes, uint64_t new_length)
{
    invalidate(q, offset, bytes, new_length, 0);
}

void KrnFilePagerInvalidate(struct KrnFilePager *q, uint64_t offset, uint64_t bytes)
{
    if (q) invalidate(q, offset, bytes, q->length, 1);
}

enum KrnPagerResult KrnFilePagerFill(const struct KrnFilePagerJob *job,
    const struct KrnPagerOps *ops, struct KrnPagerPage *page)
{
    if (!job || !job->serial) return KPAGER_INVALID;
    return KrnPagerPageIn(ops, job->page_size, KPAGER_FILE, job->offset, job->length, page);
}

static struct KrnFilePagerSlot *match_job(struct KrnFilePager *q,
    const struct KrnFilePagerJob *job, unsigned state)
{
    if (!q || !q->slots || !job || job->owner != q || job->slot >= q->count) return NULL;
    struct KrnFilePagerSlot *s = &q->slots[job->slot];
    return s->state == state && s->serial == job->serial ? s : NULL;
}

enum KrnFilePublication KrnFilePagerFinish(struct KrnFilePager *q,
    const struct KrnFilePagerJob *job, enum KrnPagerResult result,
    uintptr_t physical, const struct KrnMappingOps *ops)
{
    struct KrnFilePagerSlot *s = match_job(q, job, RUNNING);
    if (!s || !ops || !ops->install || job->offset != position(s) ||
        job->page_size != s->request.mapping->page_size) return KFILE_INVALID;
    struct KrnMappingObject *m = s->request.mapping;
    struct KrnMappingPage *p = KrnMappingPageAt(m, s->request.page);
    if (!p || p->state != KMAP_LOADING || p->generation != s->request.generation)
        return KFILE_INVALID;
    s->state = FINISHED;
    int closed = m->closing || s->io.domain->closing;
    if (closed || s->stale || result == KPAGER_CANCELLED) {
        p->state = KMAP_ABSENT;
        p->error = 0;
        --m->in_flight;
        return closed ? KFILE_CLOSED : KFILE_RETRY;
    }
    return KrnMappingComplete(&s->request, physical, result, ops)
        ? KFILE_INSTALLED : KFILE_FAILED;
}

int KrnFilePagerRetire(struct KrnFilePager *q, const struct KrnFilePagerJob *job)
{
    struct KrnFilePagerSlot *s = match_job(q, job, FINISHED);
    if (!s || !KrnMappingDomainRelease(&s->io)) return 0;
    *s = (struct KrnFilePagerSlot){0};
    return 1;
}
