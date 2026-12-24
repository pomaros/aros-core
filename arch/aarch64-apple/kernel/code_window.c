/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The code window's virtual allocator and its pool of physical pages
 *       (integration memo 2026-10-23-GROWABLE-CODE-ARENA, steps 2 to 4).
 *
 * A request reserves a run of window pages under the lock, then backs the
 * pages outside it, up to 64 at a time: taking a block from Exec and mapping take their own locks
 * and may call Exec, which a spinlock with interrupts masked must not wait
 * for. A run is live once all its pages are backed. A free ends its life
 * under the lock first, so that two frees of one run cannot both unmap it,
 * then gives each page back and only then releases the reservation, so that
 * no request maps over a page being unmapped. Reservation is first fit from
 * the bottom, so that the hunks of one segment, which LoadSeg allocates one
 * by one, stay adjacent.
 *
 * The pool holds 2 MiB blocks of RAM taken from Exec and out of the identity
 * map. Pages are taken from blocks that have free ones; a block whose pages
 * are all free again goes back to Exec, except a few kept so that a program
 * that loads and quits does not move blocks back and forth.
 *
 * A reservation (MEMF_RESERVE) is a live run with no page behind it: a
 * protection change that grants access commits the pages it covers, one
 * that removes all access gives them back. V8's code range and
 * PartitionAlloc's pools reserve far more than they touch.
 */

#include "code_window.h"
#include "memory_lock.h"
#include "page_bitmap.h"

#include <aros/apple/page_arena.h>

#define WINDOW_PAGES ((uint32_t)(AROS_APPLE_CODE_WINDOW_BYTES / AROS_APPLE_PAGE_SIZE))
#define BLOCK_PAGES ((uint32_t)(AROS_APPLE_CODE_WINDOW_BLOCK / AROS_APPLE_PAGE_SIZE))
#define POOL_RESERVE_BLOCKS 4U
#define POOL_HASH 4096U

struct PoolBlock {
    struct PoolBlock *hash_next;
    struct PoolBlock *partial_next;     /* blocks with a free page */
    struct PoolBlock *partial_previous;
    uint64_t physical;
    uint64_t saved;
    uint64_t used[BLOCK_PAGES / 64U];
    uint32_t used_count;
};

static uint64_t window_reserved[WINDOW_PAGES / 64U];
static uint64_t window_live[WINDOW_PAGES / 64U];
static uint64_t window_lazy[WINDOW_PAGES / 64U];     /* pages of reservations */
static uint64_t window_foreign[WINDOW_PAGES / 64U];  /* pages of foreign runs */
static uint64_t window_foreign_end[WINDOW_PAGES / 64U]; /* each run's last page */
static struct PoolBlock *pool_hash[POOL_HASH];
static struct PoolBlock *pool_partial;
static uint32_t pool_empty_blocks;
static struct AROSAppleCodeWindowStats window_stats;
static struct AROSAppleMemoryLock window_lock;

int AROSAppleCodeWindowContains(const void *address, uintptr_t length)
{
    uintptr_t start = (uintptr_t)address;

    return start >= AROS_APPLE_CODE_WINDOW_BASE &&
        start - AROS_APPLE_CODE_WINDOW_BASE < AROS_APPLE_CODE_WINDOW_BYTES &&
        length <= AROS_APPLE_CODE_WINDOW_BYTES -
            (start - AROS_APPLE_CODE_WINDOW_BASE);
}

static uintptr_t page_address(uint32_t page)
{
    return (uintptr_t)(AROS_APPLE_CODE_WINDOW_BASE +
        (uint64_t)page * AROS_APPLE_PAGE_SIZE);
}

static uint32_t hash_of(uint64_t physical)
{
    return (uint32_t)(physical / AROS_APPLE_CODE_WINDOW_BLOCK) % POOL_HASH;
}

/* With the lock held */
static void partial_add(struct PoolBlock *block)
{
    block->partial_previous = NULL;
    block->partial_next = pool_partial;
    if (pool_partial != NULL)
        pool_partial->partial_previous = block;
    pool_partial = block;
}

/* With the lock held */
static void partial_remove(struct PoolBlock *block)
{
    if (block->partial_previous != NULL)
        block->partial_previous->partial_next = block->partial_next;
    else
        pool_partial = block->partial_next;
    if (block->partial_next != NULL)
        block->partial_next->partial_previous = block->partial_previous;
    block->partial_next = block->partial_previous = NULL;
}

/* Up to count physical pages for the window: from one block with free pages,
 * else from a new block given up by Exec. Returns how many; 0 when Exec has
 * none to give. */
static uint32_t pool_take(const struct AROSAppleCodeWindowOps *ops,
    uint64_t *pages, uint32_t count)
{
    for (;;) {
        uint64_t saved = AROSAppleMemoryLockAcquire(&window_lock);
        struct PoolBlock *block = pool_partial;
        uint64_t physical, kept;

        if (block != NULL) {
            uint32_t page = 0, taken = 0;

            if (block->used_count == 0)
                --pool_empty_blocks;
            while (taken < count && block->used_count < BLOCK_PAGES) {
                page = page_bitmap_next(block->used, page, BLOCK_PAGES, 0);
                page_bitmap_set(block->used, page, 1);
                ++block->used_count;
                pages[taken++] = block->physical + (uint64_t)page * AROS_APPLE_PAGE_SIZE;
            }
            if (block->used_count == BLOCK_PAGES)
                partial_remove(block);
            AROSAppleMemoryLockRelease(&window_lock, saved);
            return taken;
        }
        AROSAppleMemoryLockRelease(&window_lock, saved);

        block = ops->allocate(ops->context, sizeof(*block));
        if (block == NULL)
            return 0;
        physical = ops->take_block(ops->context, &kept);
        if (physical == 0) {
            ops->release(ops->context, block, sizeof(*block));
            return 0;
        }
        for (uint32_t word = 0; word < BLOCK_PAGES / 64U; ++word)
            block->used[word] = 0;
        block->used_count = 0;
        block->physical = physical;
        block->saved = kept;
        saved = AROSAppleMemoryLockAcquire(&window_lock);
        block->hash_next = pool_hash[hash_of(physical)];
        pool_hash[hash_of(physical)] = block;
        partial_add(block);
        ++pool_empty_blocks;
        ++window_stats.blocks_held;
        AROSAppleMemoryLockRelease(&window_lock, saved);
    }
}

static void pool_give(const struct AROSAppleCodeWindowOps *ops, uint64_t physical)
{
    uint64_t saved = AROSAppleMemoryLockAcquire(&window_lock);
    uint64_t base = physical & ~(AROS_APPLE_CODE_WINDOW_BLOCK - 1U);
    struct PoolBlock **link = &pool_hash[hash_of(base)];
    struct PoolBlock *block;

    while ((block = *link) != NULL && block->physical != base)
        link = &block->hash_next;
    if (block == NULL) {
        AROSAppleMemoryLockRelease(&window_lock, saved);
        return;
    }
    page_bitmap_set(block->used,
        (uint32_t)((physical - base) / AROS_APPLE_PAGE_SIZE), 0);
    if (block->used_count-- == BLOCK_PAGES)
        partial_add(block);
    if (block->used_count != 0 || ++pool_empty_blocks <= POOL_RESERVE_BLOCKS) {
        AROSAppleMemoryLockRelease(&window_lock, saved);
        return;
    }
    /* More empty blocks than the reserve: this one goes back to Exec */
    *link = block->hash_next;
    partial_remove(block);
    --pool_empty_blocks;
    --window_stats.blocks_held;
    AROSAppleMemoryLockRelease(&window_lock, saved);
    ops->give_block(ops->context, block->physical, block->saved);
    ops->release(ops->context, block, sizeof(*block));
}

static void release(uint32_t first, uint32_t pages)
{
    uint64_t saved = AROSAppleMemoryLockAcquire(&window_lock);

    page_bitmap_fill(window_reserved, first, first + pages, 0);
    AROSAppleMemoryLockRelease(&window_lock, saved);
}

/* Unmap the backed pages of [first, first + pages), give them back */
static void unback(const struct AROSAppleCodeWindowOps *ops,
    uint32_t first, uint32_t pages)
{
    uint64_t saved, physical[AROS_APPLE_CODE_WINDOW_RUN];
    uint32_t index = 0, backed = 0, executable_pages = 0;

    while (index < pages) {
        uint32_t count = pages - index < AROS_APPLE_CODE_WINDOW_RUN ?
            pages - index : AROS_APPLE_CODE_WINDOW_RUN;
        uint32_t page, found = 0;

        executable_pages += ops->unmap(ops->context,
            page_address(first + index), physical, count);
        for (page = 0; page < count; ++page)
            if (physical[page] != 0) {
                pool_give(ops, physical[page]);
                ++found;
            }
        backed += found;
        index += count;
        if (found == 0 && index < pages)
            /* A reservation is mostly holes: gigabytes, with a few pages.
             * Go on with the next page that has a mapping. */
            index = (uint32_t)((ops->next_backed(ops->context,
                page_address(first + index), page_address(first + pages)) -
                page_address(first)) / AROS_APPLE_PAGE_SIZE);
    }
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    window_stats.pages_in_use -= backed;
    window_stats.exec_retired += executable_pages;
    AROSAppleMemoryLockRelease(&window_lock, saved);
}

/* Back pages that have no mapping, from first on, with cleared memory: how
 * many, at most one run; 0 when there is no memory or no table, or when
 * another task has just mapped the first one. */
static uint32_t back(const struct AROSAppleCodeWindowOps *ops,
    uint32_t first, uint32_t pages)
{
    uint64_t physical[AROS_APPLE_CODE_WINDOW_RUN];
    uint32_t taken = pool_take(ops, physical, pages < AROS_APPLE_CODE_WINDOW_RUN ?
        pages : AROS_APPLE_CODE_WINDOW_RUN);
    uint32_t mapped = taken != 0 ?
        ops->map(ops->context, page_address(first), physical, taken) : 0;

    while (taken > mapped)
        pool_give(ops, physical[--taken]);
    /* A page leaves another task's hands: never show its contents */
    if (mapped != 0)
        ops->clear(ops->context, page_address(first), mapped);
    return mapped;
}

/* With the lock held: reserve a free run, at requested when given */
static int reserve_run(void *requested, uint32_t pages, uint32_t *first)
{
    int found;

    if (requested != NULL) {
        *first = (uint32_t)(((uintptr_t)requested - AROS_APPLE_CODE_WINDOW_BASE) /
            AROS_APPLE_PAGE_SIZE);
        found = page_bitmap_next(window_reserved, *first, *first + pages, 1) ==
            *first + pages;
    } else
        found = page_bitmap_find_up(window_reserved, 0, WINDOW_PAGES - pages,
            pages, first);
    if (found)
        page_bitmap_fill(window_reserved, *first, *first + pages, 1);
    return found;
}

void *AROSAppleCodeWindowAllocate(const struct AROSAppleCodeWindowOps *ops,
    void *requested, uintptr_t length)
{
    uint32_t pages, first = 0, index, count;
    uint64_t saved;
    int found;

    if (ops == NULL || length == 0 ||
        length > AROS_APPLE_CODE_WINDOW_BYTES)
        return NULL;
    pages = (uint32_t)((length + AROS_APPLE_PAGE_SIZE - 1U) /
        AROS_APPLE_PAGE_SIZE);
    if (requested != NULL &&
        (!AROSAppleCodeWindowContains(requested, length) ||
         ((uintptr_t)requested & (AROS_APPLE_PAGE_SIZE - 1U)) != 0))
        return NULL;

    saved = AROSAppleMemoryLockAcquire(&window_lock);
    found = reserve_run(requested, pages, &first);
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!found)
        return NULL;

    for (index = 0; index < pages; index += count) {
        count = back(ops, first + index, pages - index);
        if (count == 0) {
            saved = AROSAppleMemoryLockAcquire(&window_lock);
            window_stats.pages_in_use += index;
            AROSAppleMemoryLockRelease(&window_lock, saved);
            unback(ops, first, index);
            release(first, pages);
            return NULL;
        }
    }
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    page_bitmap_fill(window_live, first, first + pages, 1);
    window_stats.pages_in_use += pages;
    ++window_stats.allocation_count;
    AROSAppleMemoryLockRelease(&window_lock, saved);
    return (void *)page_address(first);
}

int AROSAppleCodeWindowFree(const struct AROSAppleCodeWindowOps *ops,
    void *address, uintptr_t length)
{
    uint32_t pages, first;
    uint64_t saved;
    int owned;

    if (ops == NULL || length == 0 ||
        !AROSAppleCodeWindowContains(address, length) ||
        ((uintptr_t)address & (AROS_APPLE_PAGE_SIZE - 1U)) != 0)
        return 0;
    pages = (uint32_t)((length + AROS_APPLE_PAGE_SIZE - 1U) /
        AROS_APPLE_PAGE_SIZE);
    first = (uint32_t)(((uintptr_t)address - AROS_APPLE_CODE_WINDOW_BASE) /
        AROS_APPLE_PAGE_SIZE);

    /* End the run's life first: a second free of it then finds it dead */
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    owned = page_bitmap_next(window_live, first, first + pages, 0) ==
        first + pages;
    if (owned) {
        page_bitmap_fill(window_live, first, first + pages, 0);
        window_stats.pages_reserved -=
            page_bitmap_count(window_lazy, first, first + pages);
        page_bitmap_fill(window_lazy, first, first + pages, 0);
        ++window_stats.free_count;
    }
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!owned)
        return 0;
    unback(ops, first, pages);
    release(first, pages);
    return 1;
}

void *AROSAppleCodeWindowReserve(const struct AROSAppleCodeWindowOps *ops,
    void *requested, uintptr_t length)
{
    uint32_t pages, first = 0;
    uint64_t saved;
    int found;

    if (ops == NULL || length == 0 || length > AROS_APPLE_CODE_WINDOW_BYTES)
        return NULL;
    pages = (uint32_t)((length + AROS_APPLE_PAGE_SIZE - 1U) /
        AROS_APPLE_PAGE_SIZE);
    if (requested != NULL &&
        (!AROSAppleCodeWindowContains(requested, length) ||
         ((uintptr_t)requested & (AROS_APPLE_PAGE_SIZE - 1U)) != 0))
        return NULL;
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    found = reserve_run(requested, pages, &first);
    if (found) {
        page_bitmap_fill(window_live, first, first + pages, 1);
        page_bitmap_fill(window_lazy, first, first + pages, 1);
        window_stats.pages_reserved += pages;
        ++window_stats.allocation_count;
    }
    AROSAppleMemoryLockRelease(&window_lock, saved);
    return found ? (void *)page_address(first) : NULL;
}

/* The page range of [address, address + length), or 0 outside the window */
static int range_of(void *address, uintptr_t length, uint32_t *first,
    uint32_t *pages)
{
    uintptr_t start, end;

    if (length == 0 || !AROSAppleCodeWindowContains(address, length))
        return 0;
    start = (uintptr_t)address & ~(uintptr_t)(AROS_APPLE_PAGE_SIZE - 1U);
    end = ((uintptr_t)address + length + AROS_APPLE_PAGE_SIZE - 1U) &
        ~(uintptr_t)(AROS_APPLE_PAGE_SIZE - 1U);
    *first = (uint32_t)((start - AROS_APPLE_CODE_WINDOW_BASE) / AROS_APPLE_PAGE_SIZE);
    *pages = (uint32_t)((end - start) / AROS_APPLE_PAGE_SIZE);
    return 1;
}

/* With the lock held: every page live and part of a reservation */
static int all_lazy(uint32_t first, uint32_t pages)
{
    return page_bitmap_next(window_live, first, first + pages, 0) ==
            first + pages &&
        page_bitmap_next(window_lazy, first, first + pages, 0) ==
            first + pages;
}

int AROSAppleCodeWindowCommit(const struct AROSAppleCodeWindowOps *ops,
    void *address, uintptr_t length)
{
    uint32_t first, pages, index, count, page = 0, added = 0;
    uint64_t saved, physical[AROS_APPLE_CODE_WINDOW_RUN];
    int lazy;

    if (ops == NULL || !range_of(address, length, &first, &pages))
        return -1;
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    lazy = all_lazy(first, pages);
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!lazy)
        return -1;
    for (index = 0; index < pages; index += count) {
        count = pages - index < AROS_APPLE_CODE_WINDOW_RUN ?
            pages - index : AROS_APPLE_CODE_WINDOW_RUN;
        ops->physical(ops->context, page_address(first + index), physical, count);
        for (page = 0; page < count; ) {
            uint32_t hole = page, done;

            while (hole < count && physical[hole] == 0)
                ++hole;
            if (hole == page) {
                ++page;
                continue;
            }
            done = back(ops, first + index + page, hole - page);
            added += done;
            page += done;
            if (done == 0) {
                /* Another task committed it meanwhile; else out of memory */
                ops->physical(ops->context, page_address(first + index + page),
                    &physical[page], 1);
                if (physical[page] == 0)
                    break;
            }
        }
        if (page < count)
            break;
    }
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    window_stats.pages_in_use += added;
    AROSAppleMemoryLockRelease(&window_lock, saved);
    return index >= pages;
}

int AROSAppleCodeWindowDecommit(const struct AROSAppleCodeWindowOps *ops,
    void *address, uintptr_t length)
{
    uint32_t first, pages;
    uint64_t saved;
    int lazy;

    if (ops == NULL || !range_of(address, length, &first, &pages))
        return 0;
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    lazy = all_lazy(first, pages);
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!lazy)
        return 0;
    unback(ops, first, pages);
    return 1;
}

static void unmap_foreign(const struct AROSAppleCodeWindowOps *ops,
    uint32_t first, uint32_t pages)
{
    uint64_t physical[AROS_APPLE_CODE_WINDOW_RUN];

    while (pages != 0) {
        uint32_t count = pages < AROS_APPLE_CODE_WINDOW_RUN ?
            pages : AROS_APPLE_CODE_WINDOW_RUN;

        (void)ops->unmap(ops->context, page_address(first), physical, count);
        first += count;
        pages -= count;
    }
}

void *AROSAppleCodeWindowMapForeign(const struct AROSAppleCodeWindowOps *ops,
    const uintptr_t *physical, uint32_t pages)
{
    uint32_t first = 0, index, count;
    uint64_t saved;
    int found;

    if (ops == NULL || physical == NULL || pages == 0 || pages > WINDOW_PAGES)
        return NULL;
    for (index = 0; index < pages; ++index)
        if (physical[index] == 0 || (physical[index] & (AROS_APPLE_PAGE_SIZE - 1U)) != 0)
            return NULL;
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    found = reserve_run(NULL, pages, &first);
    if (found) {
        page_bitmap_fill(window_foreign, first, first + pages, 1);
        page_bitmap_set(window_foreign_end, first + pages - 1U, 1);
    }
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!found)
        return NULL;
    for (index = 0; index < pages; index += count) {
        uint64_t run[AROS_APPLE_CODE_WINDOW_RUN];
        uint32_t page, done;

        count = pages - index < AROS_APPLE_CODE_WINDOW_RUN ?
            pages - index : AROS_APPLE_CODE_WINDOW_RUN;
        for (page = 0; page < count; ++page)
            run[page] = physical[index + page];
        done = ops->map(ops->context, page_address(first + index), run, count);
        if (done != count) {
            index += done;
            break;
        }
    }
    if (index == pages)
        return (void *)page_address(first);

    /* Out of tables: take the run back without touching its owner's pages */
    unmap_foreign(ops, first, index);
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    page_bitmap_fill(window_foreign, first, first + pages, 0);
    page_bitmap_set(window_foreign_end, first + pages - 1U, 0);
    AROSAppleMemoryLockRelease(&window_lock, saved);
    release(first, pages);
    return NULL;
}

int AROSAppleCodeWindowUnmapForeign(const struct AROSAppleCodeWindowOps *ops,
    void *address, uint32_t pages)
{
    uint32_t first, count;
    uint64_t saved;
    int whole;

    if (ops == NULL || pages == 0 ||
        ((uintptr_t)address & (AROS_APPLE_PAGE_SIZE - 1U)) != 0 ||
        !range_of(address, (uintptr_t)pages * AROS_APPLE_PAGE_SIZE, &first, &count))
        return 0;
    /* Exactly one run: every page foreign, its end here and nowhere before,
     * and no foreign page continuing it from before its start */
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    whole = page_bitmap_next(window_foreign, first, first + pages, 0) == first + pages &&
        page_bitmap_next(window_foreign_end, first, first + pages, 1) == first + pages - 1U &&
        (first == 0 || !page_bitmap_test(window_foreign, first - 1U) ||
         page_bitmap_test(window_foreign_end, first - 1U));
    if (whole) {
        page_bitmap_fill(window_foreign, first, first + pages, 0);
        page_bitmap_set(window_foreign_end, first + pages - 1U, 0);
    }
    AROSAppleMemoryLockRelease(&window_lock, saved);
    if (!whole)
        return 0;
    unmap_foreign(ops, first, pages);
    release(first, pages);
    return 1;
}

void AROSAppleCodeWindowGetStats(struct AROSAppleCodeWindowStats *stats)
{
    uint64_t saved;

    if (stats == NULL)
        return;
    saved = AROSAppleMemoryLockAcquire(&window_lock);
    *stats = window_stats;
    AROSAppleMemoryLockRelease(&window_lock, saved);
}
