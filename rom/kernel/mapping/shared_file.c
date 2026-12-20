/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#include "shared_file.h"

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
    if (!file || !view || view->mapping || !m || !m->shared || !m->pages ||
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

uint64_t KrnSharedFreezeRange(struct KrnSharedFile *file, uint64_t offset, size_t length,
    struct KrnSharedFreeze *storage, size_t capacity, const struct KrnMappingOps *ops)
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
            if (p->state == KMAP_ABSENT) continue;
            if ((p->state != KMAP_CLEAN && p->state != KMAP_DIRTY) ||
                !p->physical || p->generation == UINT64_MAX || count >= capacity)
                return 0;
            storage[count++] = (struct KrnSharedFreeze){
                {m, (size_t)(p - m->pages), p->generation}, p->state};
        }
    }
    if (!count) return 0;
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

int KrnSharedThaw(struct KrnSharedFile *file, uint64_t ticket, int durable, int error)
{
    if (!file || !file->frozen || ticket != file->generation || (durable && error)) return 0;
    for (size_t i = 0; i < file->count; ++i) {
        struct KrnMappingRequest *r = &file->frozen[i].request;
        struct KrnMappingPage *p = &r->mapping->pages[r->page];
        if (p->state != KMAP_WRITEBACK || p->generation != r->generation)
            return 0;
    }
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
