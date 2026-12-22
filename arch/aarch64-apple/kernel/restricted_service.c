/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include "restricted_service.h"
#include <string.h>
#define PAGE 4096U
_Static_assert(KS_RUNNING==AROS_RESTRICTED_RUNNING && KS_CANCELLED==AROS_RESTRICTED_CANCELLED,"public work states");
static struct KrnBufferRegistry registry;
static struct AROSRestrictedSpace *spaces;
static struct AROSRestrictedSharedBacking *shared_backings;
static uint64_t reservation_generation;
/* Generation storage outlives every service object and never resets on close. */
static struct AROSRestrictedService *active;
static uint64_t channel_generation;
/* Channel handles are consecutive: a controller completes and wakes by
 * handle for every call it serves, with hundreds of channels open. */
#define CHANNEL_INDEX 256U
static struct AROSRestrictedService *channel_index[CHANNEL_INDEX];
static struct AROSRestrictedService *channel_lookup(uint64_t handle)
{
    if (!handle) return NULL;
    struct AROSRestrictedService *s=channel_index[handle%CHANNEL_INDEX];
    while (s && s->channel!=handle) s=s->index_next;
    return s;
}
/* Index of uniquely owned private and shared backing, for constant-time alias
 * refusal. Shared views borrow an object's entry instead of entering again.
 * Open addressing with linear probing and backward-shift deletion lets a
 * lookup end at the first empty slot. The arena bounds the combined load. */
/* The index is sized by the page arena that actually backs restricted pages
 * and taken from it the first time a space or shared backing is created, so
 * a system that never runs a restricted domain carries none of it. Twice the
 * arena's page count keeps the load at most one half; the arena grows the
 * index when it grows itself (AROSRestrictedServiceIndexGrow). */
static uintptr_t *backing_index;
static size_t index_mask;
size_t AROSRestrictedServiceIndexSlotsFor(size_t pages)
{
    size_t n=1024;
    while (n<pages*2U && n<=SIZE_MAX/2U) n<<=1;
    return n;
}
#if defined(__AROS__)
#include "page_allocator.h"
#include "rescue.h"
static uintptr_t *index_storage(size_t *slots)
{
    size_t n=AROSRestrictedServiceIndexSlotsFor(AROSApplePageArenaPages());
    *slots=n;
    return (uintptr_t *)AROSApplePageTableAllocate(n*sizeof(uintptr_t));
}
#else
#include <stdlib.h>
#define AROSAppleKernelStopHere() abort()
static uintptr_t *index_storage(size_t *slots)
{
    *slots=AROS_RESTRICTED_INDEX_SLOTS;
    return (uintptr_t *)calloc(AROS_RESTRICTED_INDEX_SLOTS,sizeof(uintptr_t));
}
#endif
static int index_ready(void)
{
    size_t slots;
    uintptr_t *storage;
    if (backing_index) return 1;
    if (!(storage=index_storage(&slots)) || !slots || (slots&(slots-1))) return 0;
    index_mask=slots-1;backing_index=storage;
    return 1;
}
#define INDEX_MASK index_mask
static size_t index_home(uintptr_t pa)
{ return (size_t)(((uint64_t)(pa>>12)*UINT64_C(0x9e3779b97f4a7c15))>>32)&INDEX_MASK; }
size_t AROSRestrictedServiceIndexSlots(void)
{ return backing_index ? index_mask+1 : 0; }
void AROSRestrictedServiceIndexGrow(uintptr_t *storage,size_t slots,
    uintptr_t **old,size_t *old_slots)
{
    uintptr_t *previous=backing_index;
    size_t count=previous ? index_mask+1 : 0;
    *old=previous;*old_slots=count;
    backing_index=storage;index_mask=slots-1;
    for (size_t i=0;i<count;++i)
        if (previous[i]) {
            size_t j=index_home(previous[i]);
            while (backing_index[j]) j=(j+1)&INDEX_MASK;
            backing_index[j]=previous[i];
        }
}
static int index_contains(uintptr_t pa)
{
    if (!backing_index) return 0;
    for (size_t i=index_home(pa);backing_index[i];i=(i+1)&INDEX_MASK)
        if (backing_index[i]==pa) return 1;
    return 0;
}
static void index_insert(uintptr_t pa)
{
    size_t i=index_home(pa);
    while (backing_index[i]) i=(i+1)&INDEX_MASK;
    backing_index[i]=pa;
}
static void index_remove(uintptr_t pa)
{
    if (!backing_index) return;
    size_t i=index_home(pa);
    while (backing_index[i]!=pa) { if (!backing_index[i]) return;i=(i+1)&INDEX_MASK; }
    for (size_t j=(i+1)&INDEX_MASK;backing_index[j];j=(j+1)&INDEX_MASK) {
        size_t home=index_home(backing_index[j]);
        /* Move j into the hole unless its home lies cyclically in (i,j]. */
        if (((j-home)&INDEX_MASK)>=((j-i)&INDEX_MASK)) { backing_index[i]=backing_index[j];i=j; }
    }
    backing_index[i]=0;
}
/* Backing entry of a page, NULL while its chunk is missing. */
static uintptr_t *backing_at(const struct AROSRestrictedRegion *r,size_t page)
{
    if (page>=r->mapping.page_count) return NULL;
    page+=r->mapping.chunk_offset;
    uintptr_t *chunk=r->backing[page/r->mapping.chunk_pages];
    return chunk ? &chunk[page%r->mapping.chunk_pages] : NULL;
}
static uintptr_t backing_of(const struct AROSRestrictedRegion *r,size_t page)
{
    uintptr_t *entry=backing_at(r,page);
    return entry ? *entry : 0;
}
static int physical_in_use(uintptr_t pa)
{
    for (struct AROSRestrictedSpace *s=spaces;s;s=s->next)
        if (s->backing==pa) return 1;
    return index_contains(pa);
}
static int shared_registered(struct AROSRestrictedSharedBacking *backing)
{
    for (struct AROSRestrictedSharedBacking *b=shared_backings;b;b=b->next)
        if (b==backing) return 1;
    return 0;
}
/* All aliases share the coordinator. Refuse conflicting permissions before
 * changing any descriptor; a failed transaction blocks mutation of its object. */
static int shared_publication_policy(struct AROSRestrictedRegion *r,size_t page,
    unsigned access,unsigned *other_execute)
{
    *other_execute=0;
    if (!r->shared) return 1;
    struct AROSRestrictedSharedBacking *b=r->shared;
    size_t op=r->shared_first+page;
    if (!shared_registered(b) || (b->access_ceiling && (access&~b->access_ceiling)) ||
        (b->closing && (access&KMAP_EXEC)) || op>=b->count ||
        (b->publication && b->publication!=r)) return 0;
    /* A native view is a writable peer of every page */
    if ((access&KMAP_EXEC) && (b->native_view || b->native_pending)) return 0;
    for (struct AROSRestrictedRegion *v=b->regions;v;v=v->shared_next) {
            if (v==r || v->shared!=b || op<v->shared_first || op-v->shared_first>=v->mapping.page_count) continue;
            size_t vp=op-v->shared_first;
            uintptr_t backing=backing_of(v,vp);
            if (!backing) continue;
            struct KrnMappingPage *p=KrnMappingPageAt(&v->mapping,vp);
            if (!p || p->physical!=b->pages[op] || p->physical!=backing) return 0;
            if ((access&KMAP_EXEC) && (p->protection&KMAP_WRITE)) return 0;
            if ((access&KMAP_WRITE) && (p->protection&KMAP_EXEC)) return 0;
            if (p->protection&KMAP_EXEC) *other_execute=1;
        }
    return 1;
}
int AROSRestrictedSharedInitialize(struct AROSRestrictedSharedBacking *b,uintptr_t *pages,size_t count)
{
    if (!b || !pages || !count || b->pages || b->next || shared_registered(b) || !index_ready()) return 0;
    size_t i;
    for (i=0;i<count;++i) {
        if (!pages[i] || (pages[i]&(PAGE-1)) || physical_in_use(pages[i])) break;
        index_insert(pages[i]);
    }
    if (i!=count) {
        /* No object has been published. Return every provisional entry,
         * preserving any foreign entry that caused the refusal. */
        while (i) index_remove(pages[--i]);
        return 0;
    }
    b->pages=pages;b->count=count;b->views=0;b->closing=0;b->publication=NULL;
    b->access_ceiling=0;
    b->regions=NULL;
    b->native_view=0;b->native_pending=0;
    b->next=shared_backings;shared_backings=b;return 1;
}
/* Coordinator-serialized access through owned backing, never a guest VA.
 * Validate every touched page before changing either destination. */
static int shared_copy(struct AROSRestrictedSharedBacking *b,size_t offset,
    void *buffer,size_t length,int write)
{
    if (!b || !shared_registered(b) || b->publication || b->closing ||
        b->count>SIZE_MAX/PAGE || offset>b->count*PAGE ||
        length>b->count*PAGE-offset || length>AROS_RESTRICTED_SHARED_COPY_MAX ||
        (length && (!buffer || (uintptr_t)buffer>UINTPTR_MAX-length))) return 0;
    if (write && b->access_ceiling && !(b->access_ceiling&KMAP_WRITE)) return 0;
    if (!length) return 1;
    uintptr_t begin=(uintptr_t)buffer,end=begin+length;
    /* Native scratch storage must not alias any registered shared backing,
     * through its pages or a native view. */
    for (struct AROSRestrictedSharedBacking *other=shared_backings;other;other=other->next) {
        for (size_t i=0;i<other->count;++i)
            if (begin<other->pages[i]+PAGE && other->pages[i]<end) return 0;
        if (other->native_view && begin<other->native_view+other->count*PAGE &&
            other->native_view<end) return 0;
    }
    size_t first=offset/PAGE,last=(offset+length-1)/PAGE;
    for (size_t page=first;page<=last;++page) {
        if (!b->pages[page] || (b->pages[page]&(PAGE-1))) return 0;
        for (struct AROSRestrictedRegion *r=b->regions;r;r=r->shared_next) {
                if (r->shared!=b || page<r->shared_first || page-r->shared_first>=r->mapping.page_count) continue;
                uintptr_t backing=backing_of(r,page-r->shared_first);
                if (!backing) continue;
                struct KrnMappingPage *p=KrnMappingPageAt(&r->mapping,page-r->shared_first);
                if (!p || p->physical!=b->pages[page] || backing!=b->pages[page] ||
                    (write && (p->protection&KMAP_EXEC))) return 0;
            }
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (length==8 && !(offset&7)) {
        uint64_t value;unsigned char *bytes=(unsigned char *)&value;
        uint64_t *address=(void *)(b->pages[first]+offset%PAGE);
        if (write) {
            for (unsigned i=0;i<8;++i) bytes[i]=((unsigned char *)buffer)[i];
            __atomic_store_n(address,value,__ATOMIC_SEQ_CST);
        } else {
            value=__atomic_load_n(address,__ATOMIC_SEQ_CST);
            for (unsigned i=0;i<8;++i) ((unsigned char *)buffer)[i]=bytes[i];
        }
    } else {
        for (size_t i=0;i<length;++i) {
            size_t at=offset+i;unsigned char *address=(void *)(b->pages[at/PAGE]+at%PAGE);
            if (write) *address=((unsigned char *)buffer)[i];
            else ((unsigned char *)buffer)[i]=*address;
        }
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1;
}
int AROSRestrictedSharedRead(struct AROSRestrictedSharedBacking *b,size_t offset,void *buffer,size_t length)
{return shared_copy(b,offset,buffer,length,0);}
int AROSRestrictedSharedWrite(struct AROSRestrictedSharedBacking *b,size_t offset,const void *buffer,size_t length)
{return shared_copy(b,offset,(void *)buffer,length,1);}
int AROSRestrictedSharedClose(struct AROSRestrictedSharedBacking *b)
{
    if (!b || !shared_registered(b)) return 0;
    b->closing=1;if (b->views) return 0;
    struct AROSRestrictedSharedBacking **link=&shared_backings;
    while (*link!=b) link=&(*link)->next;
    for (size_t i=0;i<b->count;++i) index_remove(b->pages[i]);
    *link=b->next;b->next=NULL;b->pages=NULL;b->count=0;return 1;
}
int AROSRestrictedSharedViewBegin(struct AROSRestrictedSharedBacking *b)
{
    if (!b || b->closing || !shared_registered(b) || b->publication ||
        (b->access_ceiling && !(b->access_ceiling&KMAP_WRITE)) ||
        b->native_view || b->native_pending || b->views==SIZE_MAX) return 0;
    /* No page may be executable through any domain view */
    for (struct AROSRestrictedRegion *r=b->regions;r;r=r->shared_next) {
            if (r->shared!=b) continue;
            for (size_t page=0;page<r->mapping.page_count;++page)
                if (backing_of(r,page) && (KrnMappingPageAt(&r->mapping,page)->protection&KMAP_EXEC)) return 0;
        }
    b->native_pending=1;++b->views;return 1;
}
int AROSRestrictedSharedViewCommit(struct AROSRestrictedSharedBacking *b,uintptr_t address)
{
    if (!b || !shared_registered(b) || !b->native_pending || b->native_view ||
        !address || (address&(PAGE-1))) return 0;
    b->native_pending=0;b->native_view=address;return 1;
}
int AROSRestrictedSharedViewAbort(struct AROSRestrictedSharedBacking *b)
{
    if (!b || !shared_registered(b) || !b->native_pending || b->native_view || !b->views) return 0;
    b->native_pending=0;--b->views;return 1;
}
int AROSRestrictedSharedViewEnd(struct AROSRestrictedSharedBacking *b,uintptr_t *address)
{
    if (!b || !address || !shared_registered(b) || !b->native_view || b->native_pending) return 0;
    *address=b->native_view;b->native_view=0;b->native_pending=1;return 1;
}
int AROSRestrictedRegionAttachShared(struct AROSRestrictedRegion *r,struct AROSRestrictedSharedBacking *b)
{
    if (!r || !b || b->count!=r->mapping.page_count) return 0;
    return AROSRestrictedRegionAttachSharedAt(r,b,0);
}
int AROSRestrictedRegionAttachSharedAt(struct AROSRestrictedRegion *r,struct AROSRestrictedSharedBacking *b,size_t first)
{
    if (!r || !r->space || r->space->domain.closing || r->mapping.closing ||
        r->shared || !b || !shared_registered(b) || b->closing || b->publication ||
        b->views==SIZE_MAX || first>b->count || r->mapping.page_count>b->count-first) return 0;
    for (size_t i=0;i<r->mapping.page_count;++i) {
        const struct KrnMappingPage *p=KrnMappingPageAt(&r->mapping,i);
        if (backing_of(r,i) || (p && p->state!=KMAP_RESERVED)) return 0;
    }
    r->shared=b;r->shared_first=first;++b->views;
    r->shared_next=b->regions;b->regions=r;return 1;
}
int AROSRestrictedRegionCommitShared(struct AROSRestrictedRegion *r,size_t page,unsigned access)
{
    if (!r || !r->space || r->space->domain.closing || !r->shared ||
        !shared_registered(r->shared) || r->shared->closing ||
        page>=r->mapping.page_count || (access&~3U)) return 0;
    uintptr_t *backing=backing_at(r,page);
    if (!backing || *backing) return 0;
    unsigned other_execute;
    if (r->shared->publication || !shared_publication_policy(r,page,access,&other_execute)) return 0;
    uintptr_t pa=r->shared->pages[r->shared_first+page];*backing=pa;
    if (KrnMappingCommitResidentPage(&r->mapping,page,pa,access,&r->space->mapops)) return 1;
    *backing=0;return 0;
}
/* The space publishes only its bootstrap mapping and embedded region mappings.
 * Recover the region from that trusted mapping instead of rescanning the
 * region list on every stack check and buffer page admission. */
static struct AROSRestrictedRegion *mapping_region(struct AROSRestrictedSpace *s,
    struct KrnMappingObject *m)
{
    if (!m || m==&s->mapping) return NULL;
    struct AROSRestrictedRegion *r=(void *)((unsigned char *)m-
        offsetof(struct AROSRestrictedRegion,mapping));
    return r->space==s ? r : NULL;
}
static int owns_page(struct AROSRestrictedSpace *s,uintptr_t va,uintptr_t pa)
{
    if (!pa || (va&(PAGE-1))) return 0;
    if (va==AROS_RESTRICTED_DATA) return pa==s->backing;
    struct AROSRestrictedRegion *r=mapping_region(s,KrnMappingLookup(&s->arena,va));
    return r && backing_of(r,(va-r->mapping.start)/PAGE)==pa;
}
static unsigned char *admit(void *opaque,const struct KrnBufferSpace *space,
    uintptr_t va,uintptr_t pa,size_t size,unsigned access)
{
    struct AROSRestrictedSpace *s=opaque;uint64_t actual;
    if (space->domain!=&s->domain || size!=PAGE || !owns_page(s,va,pa) || !AArch64UserPagePhysical(&s->hardware,s->root,s->tcr,
            va,access,1,&actual) || actual!=pa) return NULL;
    return (unsigned char *)pa;
}
static int install(void *opaque,uintptr_t va,uintptr_t pa,unsigned protection)
{
    struct AROSRestrictedSpace *s=opaque;uint64_t actual;
    if (!owns_page(s,va,pa)) return 0;
    /* The engine's JIT class becomes the hardware JIT class; every other
     * protection keeps its W^X meaning at EL0. */
    unsigned access=protection==KMAP_JIT_CLASS ?
        AARCH64_PROTECT_JIT|AARCH64_PROTECT_READ|AARCH64_PROTECT_WRITE|
            AARCH64_PROTECT_EXEC|AARCH64_PROTECT_USER :
        protection|AARCH64_PROTECT_USER;
    int ok;
    s->flush_address=va|1;
    if (AArch64MappingPhysical(&s->hardware,s->root,s->tcr,va,&actual))
        ok=actual==pa && AArch64RemapPage(&s->hardware,s->root,s->tcr,va,pa,access);
    else ok=AArch64MapPage(&s->hardware,s->root,s->tcr,va,pa,access,1);
    s->flush_address=0;
    return ok;
}
static int remove_page(void *opaque,uintptr_t va,uintptr_t pa)
{
    struct AROSRestrictedSpace *s=opaque;
    int ok=0;
    if (owns_page(s,va,pa)) {
        s->flush_address=va|1;
        ok=AArch64UnmapPage(&s->hardware,s->root,s->tcr,va,pa);
        s->flush_address=0;
    }
    return ok;
}
int AROSRestrictedSpaceInit(struct AROSRestrictedSpace *s,uint64_t principal,
    uint64_t root,uint64_t tcr,uintptr_t backing,const struct AArch64ProtectionOps *hardware)
{
    if (!s || !principal || !root || !backing || !hardware || !index_ready() ||
        s->root || physical_in_use(backing)) return 0;
    s->root=root;s->tcr=tcr;s->principal=principal;s->backing=backing;s->hardware=*hardware;
    s->mapops=(struct KrnMappingOps){s,install,remove_page};
    s->bufferops=(struct KrnBufferOps){s,admit};
    if (!KrnMappingDomainJoin(&s->domain,&s->creator,s) ||
        !KrnMappingArenaInitialize(&s->arena,AROS_RESTRICTED_LOW_BASE,
            AROS_RESTRICTED_WIDE_END-AROS_RESTRICTED_LOW_BASE,PAGE) ||
        !KrnBufferRegister(&registry,&s->registration,s->principal,&s->domain,&s->arena,&s->handle)) return 0;
    s->next=spaces;spaces=s;
    void *identity=KrnBufferLookup(&registry,s->principal,s->handle);
    if (!KrnMappingReserveAt(&s->arena,&s->mapping,AROS_RESTRICTED_DATA,PAGE,0,KMAP_READ|KMAP_WRITE,0,
        identity,&s->page,1)) return 0;
    struct KrnMappingRequest request;
    return KrnMappingFault(&s->mapping,AROS_RESTRICTED_DATA,KMAP_WRITE,1,&request,&s->mapops)==KMAP_FAULT_QUEUE &&
        KrnMappingComplete(&request,backing,0,&s->mapops) &&
        KrnMappingFault(&s->mapping,AROS_RESTRICTED_DATA,KMAP_WRITE,1,&request,&s->mapops)==KMAP_FAULT_RETRY;
}
int AROSRestrictedRegionReserve(struct AROSRestrictedSpace *s,struct AROSRestrictedRegion *r,
    uintptr_t address,size_t length,struct KrnMappingPage **chunks,uintptr_t **backing,
    size_t chunk_pages,size_t capacity)
{
    if (!s || !r || !chunks || !backing || !chunk_pages || !s->handle ||
        s->domain.closing || r->space || r->next || reservation_generation==UINT64_MAX ||
        !AROSRestrictedRangeValid(address,length) || length/PAGE>capacity) return 0;
    for (size_t i=0;i<(length/PAGE+chunk_pages-1)/chunk_pages;++i) if (backing[i]) return 0;
    void *identity=KrnBufferLookup(&registry,s->principal,s->handle);
    if (!identity || !KrnMappingReserveVirtualChunked(&s->arena,&r->mapping,address,length,
        identity,chunks,chunk_pages)) return 0;
    r->identity=++reservation_generation;
    r->space=s;r->backing=backing;r->next=s->regions;r->list_link=&s->regions;
    if (r->next) r->next->list_link=&r->next;
    s->regions=r;return 1;
}
int AROSRestrictedRegionChunkMissing(const struct AROSRestrictedRegion *r,size_t page)
{
    return r && r->space && KrnMappingChunkMissing(&r->mapping,page);
}
int AROSRestrictedRegionAttachChunk(struct AROSRestrictedRegion *r,size_t page,
    struct KrnMappingPage *pages,uintptr_t *backing)
{
    if (!pages || !backing || !AROSRestrictedRegionChunkMissing(r,page) ||
        r->space->domain.closing || r->backing[(page+r->mapping.chunk_offset)/r->mapping.chunk_pages]) return 0;
    for (size_t i=0;i<r->mapping.chunk_pages;++i) if (backing[i]) return 0;
    if (!KrnMappingAttachChunk(&r->mapping,page,pages)) return 0;
    r->backing[(page+r->mapping.chunk_offset)/r->mapping.chunk_pages]=backing;return 1;
}
enum KrnMappingCutResult AROSRestrictedRegionCut(struct AROSRestrictedRegion *r,
    uintptr_t address,size_t length,struct AROSRestrictedRegion *right)
{
    if (!r || !r->space || r->space->domain.closing || r->shared ||
        r->publication_pending || r->mapping.closing || r->mapping.in_flight ||
        !r->list_link || *r->list_link!=r ||
        (right && (right==r || right->space || right->list_link || right->next || right->identity)))
        return KMAP_CUT_INVALID;
    struct AROSRestrictedSpace *s=r->space;
    /* A decommitted hole has no owned backing as well as no live PTE. */
    if (!length || (address&(PAGE-1)) || (length&(PAGE-1)) ||
        address<r->mapping.start || address-r->mapping.start>=r->mapping.length ||
        length>r->mapping.length-(address-r->mapping.start)) return KMAP_CUT_INVALID;
    size_t first=(address-r->mapping.start)/PAGE,count=length/PAGE;
    for (size_t i=first;i<first+count;++i)
        if (backing_of(r,i)) return KMAP_CUT_INVALID;
    r->mapping.closing=1;
    enum KrnMappingCutResult result=KrnMappingCutChunked(&s->arena,&r->mapping,
        address,length,right ? &right->mapping : NULL);
    if (result==KMAP_CUT_INVALID) { r->mapping.closing=0;return result; }
    if (result==KMAP_CUT_SPLIT) {
        right->space=s;right->backing=r->backing;right->identity=r->identity;
        right->next=r->next;right->list_link=&r->next;
        if (right->next) right->next->list_link=&right->next;
        r->next=right;
    } else if (result==KMAP_CUT_RELEASED) {
        *r->list_link=r->next;
        if (r->next) r->next->list_link=r->list_link;
        r->next=NULL;r->list_link=NULL;r->space=NULL;
    }
    return result;
}

int AROSRestrictedRegionCommit(struct AROSRestrictedRegion *r,size_t page,uintptr_t pa,unsigned access)
{
    if (!r || !r->space || r->space->domain.closing || page>=r->mapping.page_count ||
        r->shared || r->publication_pending || !pa || (pa&(PAGE-1)) ||
        ((access&~(KMAP_READ|KMAP_WRITE)) && access!=KMAP_JIT_CLASS)) return 0;
    uintptr_t *backing=backing_at(r,page);
    if (!backing || *backing || physical_in_use(pa)) return 0;
    /* A JIT page is installed as data first: execute-permission cache
     * maintenance goes through the owned native alias, which exists only
     * once the page is resident. The fresh page has no other user. */
    unsigned initial=access==KMAP_JIT_CLASS ? KMAP_READ|KMAP_WRITE : access;
    *backing=pa;
    if (KrnMappingCommitResidentPage(&r->mapping,page,pa,initial,&r->space->mapops)) {
        uintptr_t released=0;
        if (access!=KMAP_JIT_CLASS ||
            KrnMappingProtectPage(&r->mapping,page,access,&r->space->mapops)) {
            index_insert(pa);return 1;
        }
        if (!KrnMappingDecommitPage(&r->mapping,page,&r->space->mapops,&released) || released!=pa)
            AROSAppleKernelStopHere(); /* a fresh leaf cannot refuse */
    }
    *backing=0;return 0;
}
/* A single-page view can exchange its backing without releasing its virtual
 * reservation. Its shared peer views and the shared object's page stay intact.
 * The caller serializes this transaction against domain execution. */
int AROSRestrictedRegionPrivatize(struct AROSRestrictedRegion *r,uintptr_t pa)
{
    if (!r || !r->space || r->space->domain.closing || r->mapping.closing ||
        r->mapping.in_flight || r->mapping.page_count!=1 || !r->shared ||
        r->publication_pending || r->shared->publication || r->shared->closing ||
        !shared_registered(r->shared) || !pa || (pa&(PAGE-1)) || physical_in_use(pa)) return 0;
    struct KrnMappingPage *p=KrnMappingPageAt(&r->mapping,0);
    uintptr_t *backing=backing_at(r,0);
    if (!p || !backing || !*backing || p->physical!=*backing ||
        p->physical!=r->shared->pages[r->shared_first] ||
        p->protection!=KMAP_READ || p->generation>UINT64_MAX-4 ||
        (p->state!=KMAP_CLEAN && p->state!=KMAP_DIRTY)) return 0;
    struct AROSRestrictedSharedBacking *b=r->shared;
    struct AROSRestrictedRegion **peer=&b->regions;
    while (*peer && *peer!=r) peer=&(*peer)->shared_next;
    if (!*peer || !b->views) return 0;
    uintptr_t old=*backing,released=0;
    memcpy((void *)pa,(const void *)old,PAGE);
    if (!KrnMappingDecommitPage(&r->mapping,0,&r->space->mapops,&released)) return 0;
    if (released!=old) AROSAppleKernelStopHere();
    *backing=pa;
    if (!KrnMappingCommitResidentPage(&r->mapping,0,pa,KMAP_READ|KMAP_WRITE,&r->space->mapops)) {
        *backing=old;
        if (!KrnMappingCommitResidentPage(&r->mapping,0,old,KMAP_READ,&r->space->mapops))
            AROSAppleKernelStopHere();
        return 0;
    }
    *peer=r->shared_next;--b->views;
    r->shared=NULL;r->shared_next=NULL;r->shared_first=0;
    index_insert(pa);
    return 1;
}

int AROSRestrictedRegionDecommit(struct AROSRestrictedRegion *r,size_t page,uintptr_t *released)
{
    if (!r || !r->space || r->space->domain.closing || page>=r->mapping.page_count || !released || r->publication_pending ||
        (r->shared && r->shared->publication)) return 0;
    if (!KrnMappingDecommitPage(&r->mapping,page,&r->space->mapops,released)) return 0;
    uintptr_t *backing=backing_at(r,page);
    if (backing) *backing=0;
    if (r->shared) *released=0;
    else if (*released) index_remove(*released);
    return 1;
}
int AROSRestrictedRegionProtect(struct AROSRestrictedRegion *r,size_t page,unsigned access)
{
    unsigned other_execute;
    return r && r->space && !r->space->domain.closing && !r->publication_pending &&
        page<r->mapping.page_count && KrnMappingPageAt(&r->mapping,page) &&
        !(KrnMappingPageAt(&r->mapping,page)->protection&KMAP_EXEC) &&
        !(access&~(KMAP_READ|KMAP_WRITE)) &&
        (!r->shared || !r->shared->publication) &&
        shared_publication_policy(r,page,access,&other_execute) &&
        KrnMappingProtectPage(&r->mapping,page,access,&r->space->mapops);
}
int AROSRestrictedRegionPublish(struct AROSRestrictedRegion *r,size_t page,
    unsigned access,const struct AROSRestrictedPublicationOps *ops)
{
    if (!r || !r->space || r->space->domain.closing ||
        r->mapping.closing || r->mapping.in_flight || !r->mapping.virtual_reservation ||
        page>=r->mapping.page_count || !ops || !ops->protect_native ||
        !KrnMappingProtectionValid(access,!r->shared) ||
        (r->publication_pending && r->publication_page!=page)) return 0;
    unsigned other_execute;
    if (!shared_publication_policy(r,page,access,&other_execute)) return 0;
    struct KrnMappingPage *p=KrnMappingPageAt(&r->mapping,page);
    if (!p || !p->physical || p->physical!=backing_of(r,page) ||
        (r->shared && p->physical!=r->shared->pages[r->shared_first+page]) ||
        (p->state!=KMAP_CLEAN && p->state!=KMAP_DIRTY) ||
        (!r->publication_pending && p->generation==UINT64_MAX)) return 0;
    /* No CPU may observe this intermediate state: native caller owns the
     * rendezvous. Keep metadata non-accessible if any later step refuses. */
    if (!KrnMappingProtectPage(&r->mapping,page,0,&r->space->mapops)) return 0;
    if (!r->publication_pending) ++p->generation;
    r->publication_pending=1;r->publication_page=page;
    if (r->shared) r->shared->publication=r;
    /* A JIT page is private: its native alias stays writable like data. */
    unsigned native=access==KMAP_JIT_CLASS ? KMAP_READ|KMAP_WRITE :
        ((access&KMAP_EXEC) || other_execute) ? KMAP_READ : KMAP_READ|KMAP_WRITE;
    if (!ops->protect_native(ops->context,p->physical,native) ||
        !KrnMappingProtectPage(&r->mapping,page,access,&r->space->mapops)) return 0;
    if (r->shared) r->shared->publication=NULL;
    r->publication_pending=0;r->publication_page=0;return 1;
}
int AROSRestrictedRegionDetach(struct AROSRestrictedRegion *r)
{
    if (!r || !r->space) return 0;
    struct AROSRestrictedSpace *s=r->space;
    struct AROSRestrictedRegion **link=r->list_link;
    if (!link || *link!=r) return 0;
    struct AROSRestrictedRegion **peer=NULL;
    if (r->shared) {
        peer=&r->shared->regions;
        while (*peer && *peer!=r) peer=&(*peer)->shared_next;
        if (!*peer) return 0;
    }
    if (!*link || !KrnMappingBeginClose(&r->mapping)) return 0;
    for (size_t i=0;i<r->mapping.page_count;++i) {
        const struct KrnMappingPage *p=KrnMappingPageAt(&r->mapping,i);
        if (!p || !p->physical) continue;
        uintptr_t released=KrnMappingReleasePage(&r->mapping,i,&s->mapops);
        if (released!=backing_of(r,i)) return 0;
        if (!r->shared) index_remove(released);
    }
    if (!KrnMappingRelease(&s->arena,&r->mapping)) return 0;
    if (r->shared) {
        *peer=r->shared_next;r->shared_next=NULL;
        if (r->shared->publication==r) r->shared->publication=NULL;
        for (size_t i=0;i<r->mapping.page_count;++i) {
            uintptr_t *backing=backing_at(r,i);
            if (backing) *backing=0;
        }
        --r->shared->views;r->shared=NULL;r->shared_first=0;
    }
    *link=r->next;
    if (r->next) r->next->list_link=link;
    r->next=NULL;r->list_link=NULL;r->space=NULL;
    r->publication_pending=0;r->publication_page=0;return 1;
}
int AROSRestrictedSpaceProtect(struct AROSRestrictedSpace *s,unsigned access)
{
    if (access!=KMAP_READ && access!=(KMAP_READ|KMAP_WRITE)) return 0;
    return s->handle && !s->domain.closing &&
        KrnMappingProtectPage(&s->mapping,0,access,&s->mapops);
}
int AROSRestrictedSpacePageIdentity(struct AROSRestrictedSpace *s,uintptr_t address,
    unsigned access,uintptr_t *physical,uint64_t *generation,uint64_t *reservation)
{
    if (!s || !s->handle || s->domain.closing || !physical || !generation || !reservation || (access!=0 && access!=KMAP_READ && access!=KMAP_WRITE && access!=KMAP_EXEC)) return 0;
    struct KrnMappingObject *m=KrnMappingLookup(&s->arena,address);
    if (!m || m->closing) return 0;
    size_t index=(address-m->start)/PAGE;struct KrnMappingPage *p=KrnMappingPageAt(m,index);
    uintptr_t va=address&~(uintptr_t)(PAGE-1);uint64_t actual;
    if (!p || !p->physical || (p->state!=KMAP_CLEAN && p->state!=KMAP_DIRTY) ||
        (access && !(p->protection&access)) || !owns_page(s,va,p->physical)) return 0;
    /* Execute identity of a JIT page proves the JIT leaf: the page is owned
     * and current, its contents are the guest's to change. */
    unsigned hardware=access==KMAP_EXEC && p->protection==KMAP_JIT_CLASS ?
        AARCH64_PROTECT_JIT : access;
    int ok=access ? AArch64UserPagePhysical(&s->hardware,s->root,s->tcr,va,hardware,1,&actual) :
        AArch64MappingPhysical(&s->hardware,s->root,s->tcr,va,&actual);
    if (!ok || actual!=p->physical) return 0;
    uint64_t identity=0;
    if (m==&s->mapping) identity=s->handle;
    else {
        struct AROSRestrictedRegion *r=mapping_region(s,m);
        if (r) identity=r->identity;
    }
    if (!identity) return 0;
    *physical=p->physical;*generation=p->generation;*reservation=identity;return 1;
}
int AROSRestrictedSpaceFaultIdentity(struct AROSRestrictedSpace *s,uintptr_t address,
    uintptr_t *physical,uint64_t *generation,uint64_t *reservation)
{
    if (AROSRestrictedSpacePageIdentity(s,address,0,physical,generation,reservation)) return 1;
    if (!s || !s->handle || s->domain.closing || !physical || !generation || !reservation) return 0;
    struct KrnMappingObject *m=KrnMappingLookup(&s->arena,address);
    if (!m || m->closing || !m->virtual_reservation) return 0;
    size_t index=(address-m->start)/PAGE;struct KrnMappingPage *p=KrnMappingPageAt(m,index);
    /* A page without a chunk is reserved at the reservation's generation. */
    if (p && (p->state!=KMAP_RESERVED || p->physical || p->generation==UINT64_MAX)) return 0;
    uint64_t actual;
    uintptr_t va=address&~(uintptr_t)(PAGE-1);
    /* A neighbouring commit can split an inherited privileged identity block
     * into leaves. Such a leaf is not resident guest backing. Commit removes
     * it from the private clone before installing the owned user page. */
    if (AArch64MappingPhysical(&s->hardware,s->root,s->tcr,va,&actual) &&
        (actual!=va || !AArch64PrivilegedPagePhysical(&s->hardware,s->root,s->tcr,va,&actual))) return 0;
    struct AROSRestrictedRegion *r=mapping_region(s,m);
    if (!r || !r->identity || backing_of(r,index) || r->publication_pending ||
        (r->shared && r->shared->publication)) return 0;
    *physical=0;*generation=p ? p->generation : m->reserved_generation;
    *reservation=r->identity;return 1;
}
int AROSRestrictedServiceInit(struct AROSRestrictedService *s,
    struct AROSRestrictedSpace *space,uint64_t requester)
{
    if (!s || !space || !requester || s->space || s->channel || s->queue.domain ||
        s->next || s->member.domain || s->closing || !space->handle || space->domain.closing ||
        space->channels==(unsigned)-1 || channel_generation==UINT64_MAX) return 0;
    struct AROSRestrictedService **link=&active;
    while (*link) {
        if (*link==s) return 0;
        link=&(*link)->next;
    }
    if (!KrnMappingDomainJoin(&space->domain,&s->member,s)) return 0;
    if (!KrnServiceInitialize(&s->queue,&space->domain)) {
        KrnMappingDomainLeave(&s->member);return 0;
    }
    s->space=space;s->principal=requester;++space->channels;
    s->channel=++channel_generation;*link=s;
    s->space_next=space->services;space->services=s;
    s->index_next=channel_index[s->channel%CHANNEL_INDEX];channel_index[s->channel%CHANNEL_INDEX]=s;
    return 1;
}

int AROSRestrictedServiceSubmit(struct AROSRestrictedService *s,uintptr_t input,uintptr_t output,size_t length)
{
    if (!s || !s->space || s->closing) return 0;
    struct AROSRestrictedSpace *space=s->space;
    int queued=KrnBufferServiceSubmit(&registry,space->principal,space->handle,s->principal,
        &s->queue,input,output,length,&space->bufferops,&s->request);
    if (queued) __atomic_store_n(&space->queue_hint,1,__ATOMIC_RELEASE);
    return queued;
}
int AROSRestrictedServiceCollect(struct AROSRestrictedService *s,uint64_t token)
{
    return s && s->space && !s->closing &&
        KrnBufferServiceCollect(&s->request,s->principal,token,&s->space->bufferops);
}
static int service_take(struct Task *worker,void *context,struct AROSRestrictedSpace *selected,struct AROSRestrictedWork *work)
{
    if (!worker || !context || !work) return 0;
    /* A controller polls each of its spaces; most polls find nothing, and
     * the scan below visits every channel of every space. The hint is
     * cleared before the scan and set again whenever a queued request was
     * seen, so a submit racing with the scan is never lost. */
    if (selected && !__atomic_exchange_n(&selected->queue_hint,0,__ATOMIC_ACQ_REL)) return 0;
    for (struct AROSRestrictedService *s=selected ? selected->services : active;s;s=selected ? s->space_next : s->next) {
        if (s->closing || s->worker || s->space->domain.closing || s->request.state!=KS_QUEUED) continue;
        size_t length;
        __atomic_store_n(&s->space->queue_hint,1,__ATOMIC_RELEASE);
        if (!KrnBufferServiceTake(&s->request,s->request.token,work->bytes,sizeof(work->bytes),&length)) return 0;
        s->worker=worker;s->worker_context=context;work->channel=s->channel;work->token=s->request.token;work->length=length;
        return 1;
    }
    return 0;
}
int AROSRestrictedServiceTake(struct Task *worker,void *context,struct AROSRestrictedWork *work)
{
    return service_take(worker,context,NULL,work);
}
int AROSRestrictedServiceTakeSpace(struct Task *worker,void *context,
    struct AROSRestrictedSpace *space,struct AROSRestrictedWork *work)
{
    return space && service_take(worker,context,space,work);
}
unsigned AROSRestrictedServiceState(struct Task *worker,const struct AROSRestrictedWork *work)
{
    if (!worker || !work) return 0;
    struct AROSRestrictedService *s=channel_lookup(work->channel);
    if (!s || s->worker!=worker ||
        s->request.token!=work->token) return 0;
    return s->request.state;
}
int AROSRestrictedServiceComplete(struct Task *worker,const struct AROSRestrictedWork *work)
{
    if (!worker || !work || work->length>sizeof(work->bytes)) return 0;
    struct AROSRestrictedService *s=channel_lookup(work->channel);
    if (!s || s->worker!=worker ||
        !KrnBufferServiceComplete(&s->request,work->token,work->bytes,work->length)) return 0;
    s->worker=NULL;s->worker_context=NULL;return 1;
}
int AROSRestrictedServiceRetireWorker(void *context)
{
    /* Exec has made this task terminal before deleting its context. Cancel
     * and acknowledge its retained staging lease without reading its stack or
     * publishing a reply. The native caller frees context storage afterward. */
    if (!context) return 1;
    for (struct AROSRestrictedService *s=active;s;s=s->next) {
        if (!s || s->worker_context!=context) continue;
        uint64_t token=s->request.token;
        if (!KrnBufferServiceCancel(&s->request,s->principal,token) ||
            !KrnBufferServiceComplete(&s->request,token,NULL,0)) return 0;
        s->worker=NULL;s->worker_context=NULL;++s->worker_retirements;
    }
    return 1;
}
int AROSRestrictedServiceClose(struct AROSRestrictedService *s)
{
    if (!s) return 0;
    if (!s->space) return !s->channel && !s->member.domain;
    s->closing=1;
    if (s->request.queue && !KrnBufferServiceCancel(&s->request,s->principal,s->request.token)) return 0;
    if (s->worker || s->request.queue) return 0;
    /* KrnServiceClose stops the entire domain; a channel owns only its request. */
    if (!KrnServiceDrained(&s->queue) || channel_lookup(s->channel)!=s ||
        !s->space->channels || !KrnMappingDomainLeave(&s->member)) return 0;
    --s->space->channels;
    struct AROSRestrictedService **link=&active;
    while (*link!=s) link=&(*link)->next;
    *link=s->next;s->next=NULL;
    for (link=&s->space->services;*link!=s;) link=&(*link)->space_next;
    *link=s->space_next;s->space_next=NULL;
    for (link=&channel_index[s->channel%CHANNEL_INDEX];*link!=s;) link=&(*link)->index_next;
    *link=s->index_next;s->index_next=NULL;
    s->queue.domain=NULL;s->channel=0;s->space=NULL;return 1;
}
void AROSRestrictedSpaceStop(struct AROSRestrictedSpace *s)
{
    if (s->handle) (void)KrnBufferClose(&registry,s->principal,s->handle);
    else if (s->root) KrnMappingDomainStop(&s->domain);
}
int AROSRestrictedSpaceClose(struct AROSRestrictedSpace *s)
{
    AROSRestrictedSpaceStop(s);
    if (s->channels) return 0;
    if (s->regions) return 0;
    if (s->handle) {
        if (s->arena.first) {
            if (!KrnMappingBeginClose(&s->mapping)) return 0;
            if (s->page.physical && KrnMappingReleasePage(&s->mapping,0,&s->mapops)!=s->backing) return 0;
            if (!KrnMappingRelease(&s->arena,&s->mapping)) return 0;
        }
        if (!KrnBufferUnregister(&registry,s->principal,s->handle)) return 0;
        struct AROSRestrictedSpace **link=&spaces;
        while (*link && *link!=s) link=&(*link)->next;
        if (!*link) return 0;
        *link=s->next;s->next=NULL;
        s->handle=0;
    }
    if (s->creator.domain && !KrnMappingDomainLeave(&s->creator)) return 0;
    return !s->root || KrnMappingDomainCanReclaim(&s->domain);
}
/* The tested portable mechanisms retain their single source of truth. */
/* API 36: a copy between native memory and committed, accessible pages of
 * the domain, for its owner. Every page of the range is validated first
 * (owned, committed, mapped with the requested access, same backing), then
 * the bytes move through the kernel's identity view of the backing. A write
 * needs a writable leaf, so published code is refused by the access check. */
int AROSRestrictedSpaceCopy(struct AROSRestrictedSpace *s,uintptr_t address,void *buffer,size_t length,unsigned access)
{
    if (!s || !s->handle || s->domain.closing || !buffer || (access!=KMAP_READ && access!=KMAP_WRITE)) return 0;
    if (!length) return 1;
    if (length>AROS_RESTRICTED_SHARED_COPY_MAX || address+length<address) return 0;
    for (unsigned pass=0;pass<2;++pass) {
        uintptr_t cursor=address;size_t left=length;unsigned char *native=buffer;
        while (left) {
            uintptr_t va=cursor&~(uintptr_t)(PAGE-1);size_t offset=cursor-va,n=PAGE-offset;
            if (n>left) n=left;
            struct KrnMappingObject *m=KrnMappingLookup(&s->arena,va);
            if (!m || m->closing) return 0;
            struct KrnMappingPage *page=KrnMappingPageAt(m,(va-m->start)/PAGE);uint64_t actual;
            if (!page || !page->physical || (page->state!=KMAP_CLEAN && page->state!=KMAP_DIRTY) ||
                !(page->protection&access) || !owns_page(s,va,page->physical) ||
                !AArch64UserPagePhysical(&s->hardware,s->root,s->tcr,va,access,1,&actual) ||
                actual!=page->physical) return 0;
            if (pass) {
                unsigned char *backing=(unsigned char *)page->physical+offset;
                if (access==KMAP_WRITE) memcpy(backing,native,n); else memcpy(native,backing,n);
            }
            cursor+=n;native+=n;left-=n;
        }
    }
    return 1;
}
#include "../../../rom/kernel/mapping/mapping.c"
#include "../../../rom/kernel/mapping/domain.c"
#include "../../../rom/kernel/mapping/service.c"
#include "../../../rom/kernel/mapping/user_buffer.c"
#include "../../../rom/kernel/mapping/user_service.c"
