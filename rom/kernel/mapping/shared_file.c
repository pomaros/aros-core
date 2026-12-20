/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#include "shared_file.h"
#include <string.h>

static struct KrnSharedView **find(struct KrnSharedFile *file, struct KrnSharedView *view)
{
    if (!file || !view) return NULL;
    struct KrnSharedView **link = &file->views;
    while (*link && *link != view) link = &(*link)->next;
    return *link ? link : NULL;
}

int KrnSharedBind(struct KrnSharedFile *file, struct KrnSharedView *view,
    struct KrnMappingObject *m)
{
    if (!file || !file->pager.slots || !file->pager.count || !view || view->mapping ||
        !m || !m->shared || !m->pages || !m->page_size ||
        !m->owner || m->closing || m->in_flight || m->resident || file->frozen)
        return 0;
    struct KrnMappingDomainPin *pin = m->owner;
    if (!pin->domain || pin->domain->closing || pin->kind != KDOMAIN_MAPPING)
        return 0;
    for (struct KrnSharedView *v = file->views; v; v = v->next) {
        struct KrnMappingObject *other = v->mapping;
        if (other->owner == pin || other->page_size != m->page_size ||
            (m->start < other->start + other->length && other->start < m->start + m->length))
            return 0;
    }
    *view = (struct KrnSharedView){m, file->views};
    file->views = view;
    return 1;
}

int KrnSharedUnbind(struct KrnSharedFile *file, struct KrnSharedView *view)
{
    struct KrnSharedView **link = find(file, view);
    if (!link || file->frozen) return 0;
    struct KrnMappingObject *m = view->mapping;
    struct KrnMappingDomainPin *pin = m->owner;
    if (!m->closing || m->resident || m->in_flight || pin->requests) return 0;
    *link = view->next;
    *view = (struct KrnSharedView){0};
    return 1;
}

static struct KrnMappingPage *at(struct KrnMappingObject *m, uint64_t pos)
{
    if (pos < m->offset || pos - m->offset >= m->length) return NULL;
    return &m->pages[(pos - m->offset) / m->page_size];
}

int KrnSharedFault(struct KrnSharedFile *file, struct KrnSharedView *view,
    uintptr_t address, unsigned access, int may_block, struct KrnMappingRequest *out,
    const struct KrnMappingOps *ops, enum KrnMappingFaultResult *result)
{
    if (!find(file, view) || !out || !result || !ops || !ops->install) return 0;
    struct KrnMappingObject *m = view->mapping;
    struct KrnMappingDomainPin *pin = m->owner;
    if (!pin->domain || pin->domain->closing) return 0;
    if (may_block && !m->closing && access && address >= m->start &&
        address - m->start < m->length) {
        size_t index = (address - m->start) / m->page_size;
        struct KrnMappingPage *p = &m->pages[index];
        uint64_t pos = m->offset + index * m->page_size;
        if (p->state == KMAP_ABSENT && !(access & ~p->protection)) {
            if (file->frozen && pos >= file->offset && pos - file->offset < file->length) {
                if (!file->count) return 0;
                *out = file->frozen[0].request;
                *result = KMAP_FAULT_WAIT;
                return 1;
            }
            for (struct KrnSharedView *v = file->views; v; v = v->next) {
                struct KrnMappingObject *alias = v->mapping;
                struct KrnMappingPage *other = at(alias, pos);
                if (!other || other == p) continue;
                if (other->state == KMAP_LOADING || other->state == KMAP_WRITEBACK) {
                    *out = (struct KrnMappingRequest){alias,
                        (size_t)(other - alias->pages), other->generation};
                    *result = KMAP_FAULT_WAIT;
                    return 1;
                }
                if (!other->physical) continue;
                /* Complete synchronously on the resident frame. A write
                 * still retries through the ordinary dirty transition. */
                *result = KrnMappingFault(m, address, access, 1, out, ops);
                if (*result == KMAP_FAULT_QUEUE)
                    *result = KrnMappingComplete(out, other->physical, 0, ops)
                        ? KMAP_FAULT_RETRY : KMAP_FAULT_TRAP;
                return 1;
            }
        }
    }
    return KrnFilePagerFault(&file->pager, pin, m, address, access, may_block,
        out, ops, result);
}

static uint64_t freeze(struct KrnSharedFile *file, uint64_t offset, size_t length,
    struct KrnSharedFreeze *storage, size_t capacity, const struct KrnMappingOps *ops,
    KrnSharedResolve resolve)
{
    if (!file || !file->views || file->frozen || !storage || !ops || !ops->install ||
        !length || offset > UINT64_MAX - length || file->generation == UINT64_MAX) return 0;
    size_t size = file->views->mapping->page_size, count = 0;
    if ((offset | length) & (size - 1)) return 0;
    for (struct KrnSharedView *v = file->views; v; v = v->next) {
        struct KrnMappingObject *m = v->mapping;
        uint64_t start = offset > m->offset ? offset : m->offset;
        uint64_t end = offset + length;
        if (end > m->offset + m->length) end = m->offset + m->length;
        for (uint64_t pos = start; pos < end; pos += size) {
            struct KrnMappingPage *p = at(m, pos);
            if (p->state == KMAP_ABSENT || (resolve && p->state == KMAP_LOADING))
                continue;
            if ((p->state != KMAP_CLEAN && p->state != KMAP_DIRTY) ||
                !p->physical || p->generation == UINT64_MAX || count >= capacity)
                return 0;
            unsigned char *resident = NULL;
            if (resolve) {
                resident = resolve(ops->context, p->physical);
                if (!resident) return 0;
            }
            storage[count++] = (struct KrnSharedFreeze){
                {m, (size_t)(p - m->pages), p->generation}, p->state, resident};
        }
    }
    if (!count && !resolve) return 0;
    ++file->generation;
    file->offset = offset;
    file->length = length;
    file->frozen = storage;
    for (size_t i = 0; i < count; ++i) {
        struct KrnMappingRequest *r = &storage[i].request;
        struct KrnMappingObject *m = r->mapping;
        struct KrnMappingPage *p = &m->pages[r->page];
        if (p->state == KMAP_DIRTY) {
            if (!KrnMappingBeginWriteback(m, r->page, r, ops)) {
                KrnSharedThaw(file, file->generation, 0, 0);
                return 0;
            }
        } else {
            /* CLEAN is already read-only. Prevent a first store from
             * making it writable until all aliases have been thawed. */
            p->state = KMAP_WRITEBACK;
            r->generation = ++p->generation;
            ++m->in_flight;
        }
        ++file->count;
    }
    return file->generation;
}

uint64_t KrnSharedFreezeRange(struct KrnSharedFile *file, uint64_t offset, size_t length,
    struct KrnSharedFreeze *storage, size_t capacity, const struct KrnMappingOps *ops)
{
    return freeze(file, offset, length, storage, capacity, ops, NULL);
}

static int current(struct KrnSharedFile *file, uint64_t ticket)
{
    if (!file || !file->frozen || ticket != file->generation) return 0;
    for (size_t i = 0; i < file->count; ++i) {
        struct KrnMappingRequest *r = &file->frozen[i].request;
        struct KrnMappingPage *p = &r->mapping->pages[r->page];
        if (p->state != KMAP_WRITEBACK || p->generation != r->generation)
            return 0;
    }
    return 1;
}

static void thaw(struct KrnSharedFile *file, int durable, int error)
{
    for (size_t i = 0; i < file->count; ++i) {
        struct KrnSharedFreeze *s = &file->frozen[i];
        struct KrnMappingRequest *r = &s->request;
        struct KrnMappingPage *p = &r->mapping->pages[r->page];
        p->state = durable ? KMAP_CLEAN : s->previous;
        if (s->previous == KMAP_DIRTY && (error || durable)) p->error = error;
        --r->mapping->in_flight;
    }
    file->count = 0;
    file->frozen = NULL;
    file->source = NULL;
}

int KrnSharedThaw(struct KrnSharedFile *file, uint64_t ticket, int durable, int error)
{
    if (!current(file, ticket) || file->source || (durable && error)) return 0;
    thaw(file, durable, error);
    return 1;
}

uint64_t KrnSharedBeginWrite(struct KrnSharedFile *file, uint64_t offset,
    const void *source, size_t requested, struct KrnSharedFreeze *storage,
    size_t capacity, const struct KrnMappingOps *ops, KrnSharedResolve resolve)
{
    if (!file || !file->views || !resolve || !source || !requested ||
        offset > UINT64_MAX - requested) return 0;
    uint64_t mask = file->views->mapping->page_size - 1;
    uint64_t start = offset < file->pager.length ? offset : file->pager.length;
    uint64_t end = offset + requested;
    if (end > UINT64_MAX - mask) return 0;
    start &= ~mask;
    end = (end + mask) & ~mask;
    if (end - start > SIZE_MAX) return 0;
    uint64_t ticket = freeze(file, start, end - start, storage, capacity, ops, resolve);
    if (!ticket) return 0;
    file->source = source;
    file->write_offset = offset;
    file->requested = requested;
    /* A worker may already have the old bytes, but not yet have published
     * them. Never wait for it from the handler which services its reads. */
    KrnFilePagerInvalidate(&file->pager, start, end - start);
    return ticket;
}

int KrnSharedEndWrite(struct KrnSharedFile *file, uint64_t ticket, size_t accepted)
{
    if (!current(file, ticket) || !file->source || accepted > file->requested)
        return 0;
    uint64_t offset = file->write_offset, end = offset + accepted;
    uint64_t old = file->pager.length;
    for (size_t i = 0; accepted && i < file->count; ++i) {
        struct KrnSharedFreeze *s = &file->frozen[i];
        struct KrnMappingObject *m = s->request.mapping;
        uint64_t base = m->offset + s->request.page * m->page_size;
        uint64_t limit = base + m->page_size;
        /* Clear only the newly exposed gap, even if a mapped store had
         * written into the zero tail of the former last page. */
        uint64_t lo = old > base ? old : base;
        uint64_t hi = offset < limit ? offset : limit;
        if (hi > lo) memset(s->resident + (lo - base), 0, hi - lo);
        lo = offset > base ? offset : base;
        hi = end < limit ? end : limit;
        if (hi > lo)
            memcpy(s->resident + (lo - base), file->source + (lo - offset), hi - lo);
    }
    if (accepted)
        KrnFilePagerChanged(&file->pager, offset, accepted, end > old ? end : old);
    thaw(file, 0, 0);
    return 1;
}

int KrnSharedReleasePage(struct KrnSharedFile *file, struct KrnSharedView *view,
    size_t index, const struct KrnMappingOps *ops, uintptr_t *released)
{
    if (!find(file, view) || !released || file->frozen) return 0;
    struct KrnMappingObject *m = view->mapping;
    uintptr_t pa = KrnMappingReleasePage(m, index, ops);
    if (!pa) return 0;
    *released = pa;
    uint64_t pos = m->offset + index * m->page_size;
    for (struct KrnSharedView *v = file->views; v; v = v->next) {
        struct KrnMappingPage *p = at(v->mapping, pos);
        if (p && p->physical == pa) *released = 0;
    }
    return 1;
}
