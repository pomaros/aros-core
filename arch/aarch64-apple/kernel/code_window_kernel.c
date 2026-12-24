/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The code window's memory and mappings on Apple silicon.
 *
 * The window's pages come from 2 MiB blocks of Exec memory. Stage two maps
 * normal RAM with 2 MiB blocks at most, so a block leaves the identity map
 * by invalidating its one L2 descriptor, and comes back by writing that
 * descriptor again: a code page has exactly one mapping, the window's, and
 * no live block is ever split. A block whose descriptor is not a 2 MiB block
 * (an older stage two, or a block a driver split) is not taken.
 *
 * Window mappings only ever turn an empty slot into a table or a page, or a
 * page into an empty slot followed by a TLB invalidation; neither breaks a
 * live block, so neither needs break-before-make or a rendezvous of the
 * other CPUs. Protection changes on window pages (read-only, executable,
 * JIT) go through KrnSetProtection like any other page.
 */

#include <aros/apple/runtime.h>
#include <aros/kernel.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include "code_window.h"
#include "kernel_base.h"
#include "page_allocator.h"

#define WINDOW_ENTRIES 512U
#define WINDOW_ADDRESS_MASK UINT64_C(0x0000fffffffff000)
#define WINDOW_TABLE UINT64_C(3)
#define WINDOW_PAGE UINT64_C(3)
/* Normal write-back memory (MAIR index 1), inner shareable, accessed,
 * not global like every native leaf (runtime_vectors.S), EL0 read-write,
 * never executable: what the arena's free pages are. */
#define WINDOW_LEAF_ATTRIBUTES \
    ((UINT64_C(1) << 2) | (UINT64_C(1) << 6) | (UINT64_C(3) << 8) | \
    (UINT64_C(1) << 10) | (UINT64_C(1) << 11) | (UINT64_C(1) << 53) | \
    (UINT64_C(1) << 54))
#define WINDOW_NEEDS_TABLES 2U
#define WINDOW_BLOCK_DESCRIPTOR UINT64_C(1)
#define WINDOW_PXN (UINT64_C(1) << 53)
#define WINDOW_UXN (UINT64_C(1) << 54)

struct WindowOperation {
    uintptr_t address;
    uint64_t physical;
    uint64_t *tables[3];
    uint32_t used;
    uint32_t count;
    uint64_t found;
    uint64_t pages[AROS_APPLE_CODE_WINDOW_RUN];
};

static struct WindowOperation window_operation;

static void clean_line(const void *address)
{
    __asm__ volatile("dc cvac, %0" :: "r"(address) : "memory");
}

/* The table under slot; with create, a spare table installed in an empty
 * slot. NULL with *needs set when a spare is missing, NULL otherwise when
 * slot holds anything but a table. */
static uint64_t *child(uint64_t *slot, int create, int *needs)
{
    uint64_t *table;
    uint32_t index;

    if ((*slot & 3U) == WINDOW_TABLE)
        return (uint64_t *)(uintptr_t)(*slot & WINDOW_ADDRESS_MASK);
    if (*slot != 0 || !create)
        return NULL;
    if (window_operation.used >= 3U ||
        window_operation.tables[window_operation.used] == NULL) {
        *needs = 1;
        return NULL;
    }
    table = window_operation.tables[window_operation.used++];
    for (index = 0; index < WINDOW_ENTRIES; ++index)
        table[index] = 0;
    for (index = 0; index < AROS_APPLE_PAGE_SIZE / 64U; ++index)
        clean_line((const uint8_t *)table + (uint64_t)index * 64U);
    __asm__ volatile("dsb ishst" ::: "memory");
    *slot = ((uintptr_t)table & WINDOW_ADDRESS_MASK) | WINDOW_TABLE;
    clean_line(slot);
    __asm__ volatile("dsb ishst" ::: "memory");
    return table;
}

/* The leaf slot of window_operation.address, at EL1 */
static uint64_t *leaf(int create, int *needs)
{
    uintptr_t address = window_operation.address;
    uint64_t root, *table;

    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(root));
    table = (uint64_t *)(uintptr_t)(root & WINDOW_ADDRESS_MASK);
    table = child(&table[(address >> 39) & 0x1ffU], create, needs);
    if (table != NULL)
        table = child(&table[(address >> 30) & 0x1ffU], create, needs);
    if (table != NULL)
        table = child(&table[(address >> 21) & 0x1ffU], create, needs);
    return table != NULL ? &table[(address >> 12) & 0x1ffU] : NULL;
}

/* How many of the pages from window_operation.address on have their leaf in
 * the same table */
static uint32_t in_table(void)
{
    uint32_t left = WINDOW_ENTRIES -
        (uint32_t)((window_operation.address >> 12) & 0x1ffU);

    return window_operation.count < left ? window_operation.count : left;
}

static void clean_slots(const uint64_t *slot, uint32_t count)
{
    uintptr_t line = (uintptr_t)slot & ~(uintptr_t)63U;

    for (; line < (uintptr_t)(slot + count); line += 64U)
        clean_line((const void *)line);
}

/* The pages of one leaf table; found says how many are mapped */
static uintptr_t map_run(void)
{
    int needs = 0;
    uint64_t *slot = leaf(1, &needs);
    uint32_t count = in_table(), index;

    window_operation.found = 0;
    if (slot == NULL)
        return needs ? WINDOW_NEEDS_TABLES : 0;
    for (index = 0; index < count && slot[index] == 0; ++index)
        slot[index] = (window_operation.pages[index] & WINDOW_ADDRESS_MASK) |
            WINDOW_LEAF_ATTRIBUTES | WINDOW_PAGE;
    if (index != 0)
        clean_slots(slot, index);
    __asm__ volatile("dsb ish; isb" ::: "memory");
    window_operation.found = index;
    return 1;
}

/* A page that is mapped, or guarded by KrnSetProtection (invalid but
 * still holding its output address), gives its physical page back. The pages
 * of one leaf table; physical counts those that were valid and executable at
 * either level. */
static uintptr_t unmap_run(void)
{
    int needs = 0;
    uint64_t *slot = leaf(0, &needs);
    uint32_t count = in_table(), index;
    uint64_t address = (uint64_t)window_operation.address >> 12;

    window_operation.count = count;
    window_operation.found = 0;
    window_operation.physical = 0;
    for (index = 0; index < count; ++index) {
        uint64_t value = slot != NULL ? slot[index] : 0;

        window_operation.pages[index] = value & WINDOW_ADDRESS_MASK;
        if (value == 0)
            continue;
        ++window_operation.found;
        window_operation.physical += (value & 1U) != 0 &&
            (value & (WINDOW_PXN | WINDOW_UXN)) != (WINDOW_PXN | WINDOW_UXN);
        slot[index] = 0;
    }
    if (window_operation.found == 0)
        return 1;
    clean_slots(slot, count);
    __asm__ volatile("dsb ishst" ::: "memory");
    for (index = 0; index < count; ++index)
        if (window_operation.pages[index] != 0)
            __asm__ volatile("tlbi vaae1is, %0" :: "r"(address + index) : "memory");
    __asm__ volatile("dsb ish; isb" ::: "memory");
    return 1;
}

/* From window_operation.address to window_operation.physical: the first
 * page with a leaf, or the end. A missing table is stepped over whole, and
 * at most one leaf table is read, so that the lock is not held for long. */
static uintptr_t next_backed_one(void)
{
    uintptr_t address = window_operation.address;
    uintptr_t end = (uintptr_t)window_operation.physical;
    uint32_t steps = 0;

    while (address < end && steps++ < WINDOW_ENTRIES) {
        uint64_t root, *table;
        unsigned shift;

        __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(root));
        table = (uint64_t *)(uintptr_t)(root & WINDOW_ADDRESS_MASK);
        for (shift = 39U; shift > 12U; shift -= 9U) {
            uint64_t slot = table[(address >> shift) & 0x1ffU];

            if ((slot & 3U) != WINDOW_TABLE)
                break;
            table = (uint64_t *)(uintptr_t)(slot & WINDOW_ADDRESS_MASK);
        }
        if (shift > 12U) {
            address = ((address >> shift) + 1U) << shift;
            continue;
        }
        do {
            if (table[(address >> 12) & 0x1ffU] != 0)
                return address;
            address += AROS_APPLE_PAGE_SIZE;
        } while (address < end && ((address >> 12) & 0x1ffU) != 0);
        break;
    }
    return address < end ? address : end;
}

static uintptr_t translate_run(void)
{
    int needs = 0;
    uint64_t *slot = leaf(0, &needs);
    uint32_t count = in_table(), index;

    window_operation.count = count;
    for (index = 0; index < count; ++index)
        window_operation.pages[index] = slot != NULL ?
            slot[index] & WINDOW_ADDRESS_MASK : 0;
    return 1;
}

/* The identity map's L2 descriptor of window_operation.address, at EL1 */
static uint64_t *identity_block_slot(void)
{
    uintptr_t address = window_operation.address;
    uint64_t root, *table;

    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(root));
    table = (uint64_t *)(uintptr_t)(root & WINDOW_ADDRESS_MASK);
    table = &table[(address >> 39) & 0x1ffU];
    if ((*table & 3U) != WINDOW_TABLE)
        return NULL;
    table = (uint64_t *)(uintptr_t)(*table & WINDOW_ADDRESS_MASK);
    table = &table[(address >> 30) & 0x1ffU];
    if ((*table & 3U) != WINDOW_TABLE)
        return NULL;
    table = (uint64_t *)(uintptr_t)(*table & WINDOW_ADDRESS_MASK);
    return &table[(address >> 21) & 0x1ffU];
}

/* The block leaves the identity map: nothing else may use it, it is ours */
static uintptr_t block_out_one(void)
{
    uint64_t *slot = identity_block_slot();

    if (slot == NULL || (*slot & 3U) != WINDOW_BLOCK_DESCRIPTOR ||
        (*slot & WINDOW_ADDRESS_MASK) != window_operation.address)
        return 0;
    window_operation.found = *slot;
    *slot = 0;
    clean_line(slot);
    __asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory");
    return 1;
}

static uintptr_t block_in_one(void)
{
    uint64_t *slot = identity_block_slot();

    if (slot == NULL || *slot != 0)
        return 0;
    *slot = window_operation.physical;
    clean_line(slot);
    __asm__ volatile("dsb ish; isb" ::: "memory");
    return 1;
}

static uint64_t take_block(void *context, uint64_t *saved)
{
    const uint64_t block = AROS_APPLE_CODE_WINDOW_BLOCK;
    uint8_t *raw = AllocMem(2U * block, MEMF_ANY);
    uint8_t *aligned;
    uintptr_t done;
    uint64_t lock;

    (void)context;
    if (raw == NULL)
        return 0;
    /* Keep the aligned 2 MiB, give the rest back */
    aligned = (uint8_t *)(((uintptr_t)raw + block - 1U) & ~(uintptr_t)(block - 1U));
    if (aligned != raw)
        FreeMem(raw, aligned - raw);
    if (aligned + block != raw + 2U * block)
        FreeMem(aligned + block, (raw + 2U * block) - (aligned + block));

    lock = AROSApplePageMapAcquire();
    window_operation.address = (uintptr_t)aligned;
    done = AROSAppleRuntimeSupervisor(block_out_one);
    *saved = window_operation.found;
    AROSAppleMemoryLockRelease(&AROSApplePageMapLock, lock);
    if (!done) {
        FreeMem(aligned, block);
        return 0;
    }
    return (uint64_t)(uintptr_t)aligned;
}

static void give_block(void *context, uint64_t physical, uint64_t saved)
{
    uint64_t lock = AROSApplePageMapAcquire();
    uintptr_t done;

    (void)context;
    window_operation.address = (uintptr_t)physical;
    window_operation.physical = saved;
    done = AROSAppleRuntimeSupervisor(block_in_one);
    AROSAppleMemoryLockRelease(&AROSApplePageMapLock, lock);
    /* A block whose identity mapping cannot be restored stays out of Exec
     * rather than be handed out without one. */
    if (done)
        FreeMem((void *)(uintptr_t)physical, AROS_APPLE_CODE_WINDOW_BLOCK);
}

static void *allocate_record(void *context, uint32_t size)
{
    (void)context;
    return AllocMem(size, MEMF_PUBLIC | MEMF_CLEAR);
}

static void release_record(void *context, void *memory, uint32_t size)
{
    (void)context;
    FreeMem(memory, size);
}

/* Up to the end of a leaf table: how many pages are mapped */
static uint32_t map_part(uintptr_t address, const uint64_t *physical, uint32_t count)
{
    uint64_t *tables[3] = { NULL, NULL, NULL };
    uintptr_t done = 0;
    uint32_t attempt, index, used = 0, mapped = 0;

    /* As KrnMapGlobal: walk without spares first; allocate them outside the
     * lock only when a table is missing, then walk again. */
    for (attempt = 0; attempt < 2U; ++attempt) {
        uint64_t saved;

        if (attempt != 0) {
            for (index = 0; index < 3U; ++index) {
                tables[index] = AROSApplePageTableAllocate(AROS_APPLE_PAGE_SIZE);
                if (tables[index] == NULL)
                    break;
            }
            if (index != 3U)
                break;
        }
        saved = AROSApplePageMapAcquire();
        window_operation.address = address;
        window_operation.count = count;
        for (index = 0; index < count; ++index)
            window_operation.pages[index] = physical[index];
        for (index = 0; index < 3U; ++index)
            window_operation.tables[index] = tables[index];
        window_operation.used = 0;
        done = AROSAppleRuntimeSupervisor(map_run);
        used = window_operation.used;
        if (done == 1)
            mapped = (uint32_t)window_operation.found;
        for (index = 0; index < 3U; ++index)
            window_operation.tables[index] = NULL;
        AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
        if (done != WINDOW_NEEDS_TABLES)
            break;
    }
    for (index = used; index < 3U; ++index)
        if (tables[index] != NULL)
            AROSApplePageFreeRaw(tables[index], AROS_APPLE_PAGE_SIZE);
    return mapped;
}

static uint32_t map_pages(void *context, uintptr_t address,
    const uint64_t *physical, uint32_t count)
{
    uint32_t mapped = 0;

    (void)context;
    while (mapped < count) {
        uintptr_t start = address + (uintptr_t)mapped * AROS_APPLE_PAGE_SIZE;
        uint32_t left = WINDOW_ENTRIES - (uint32_t)((start >> 12) & 0x1ffU);
        uint32_t part = count - mapped < left ? count - mapped : left;
        uint32_t done = map_part(start, physical + mapped, part);

        mapped += done;
        if (done != part)
            break;
    }
    return mapped;
}

static uint32_t unmap_pages(void *context, uintptr_t address,
    uint64_t *physical, uint32_t count)
{
    uint32_t executable = 0, index, part;

    (void)context;
    for (; count != 0; count -= part, physical += part,
            address += (uintptr_t)part * AROS_APPLE_PAGE_SIZE) {
        uint64_t saved = AROSApplePageMapAcquire();

        window_operation.address = address;
        window_operation.count = count;
        (void)AROSAppleRuntimeSupervisor(unmap_run);
        part = window_operation.count;
        for (index = 0; index < part; ++index)
            physical[index] = window_operation.pages[index];
        executable += (uint32_t)window_operation.physical;
        AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
    }
    return executable;
}

static uintptr_t next_backed(void *context, uintptr_t address, uintptr_t end)
{
    uint64_t saved = AROSApplePageMapAcquire();
    uintptr_t found;

    (void)context;
    window_operation.address = address;
    window_operation.physical = end;
    found = AROSAppleRuntimeSupervisor(next_backed_one);
    AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
    return found;
}

static void clear_pages(void *context, uintptr_t address, uint32_t count)
{
    uintptr_t end = address + (uintptr_t)count * AROS_APPLE_PAGE_SIZE;
    uint64_t zero;

    (void)context;
    /* DC ZVA where this exception level may use it, its block no larger than
     * a page; volatile words otherwise, never a call of the C library. */
    __asm__ volatile("mrs %0, dczid_el0" : "=r"(zero));
    if ((zero & 16U) == 0 && (UINT64_C(4) << (zero & 15U)) <= AROS_APPLE_PAGE_SIZE) {
        for (; address < end; address += UINT64_C(4) << (zero & 15U))
            __asm__ volatile("dc zva, %0" :: "r"(address) : "memory");
    } else
        for (; address < end; address += sizeof(uint64_t))
            *(volatile uint64_t *)address = 0;
}

static void physical_pages(void *context, uintptr_t address,
    uint64_t *physical, uint32_t count)
{
    uint32_t index, part;

    (void)context;
    for (; count != 0; count -= part, physical += part,
            address += (uintptr_t)part * AROS_APPLE_PAGE_SIZE) {
        uint64_t saved = AROSApplePageMapAcquire();

        window_operation.address = address;
        window_operation.count = count;
        (void)AROSAppleRuntimeSupervisor(translate_run);
        part = window_operation.count;
        for (index = 0; index < part; ++index)
            physical[index] = window_operation.pages[index];
        AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
    }
}

const struct AROSAppleCodeWindowOps AROSAppleCodeWindowKernelOps = {
    NULL, take_block, give_block, allocate_record, release_record,
    map_pages, unmap_pages, next_backed, clear_pages, physical_pages
};

void AROSAppleCodeMemoryGetStats(struct AROSApplePageAllocatorStats *stats)
{
    struct AROSAppleCodeWindowStats window;

    if (stats == NULL)
        return;
    AROSApplePageAllocatorGetStats(stats);
    AROSAppleCodeWindowGetStats(&window);
    stats->pages_in_use += window.pages_in_use;
    stats->allocation_count += window.allocation_count;
    stats->free_count += window.free_count;
    stats->rw_protection_count += window.exec_retired;
}

uint64_t AROSAppleCodeWindowPhysical(const void *address)
{
    uint64_t physical;

    if (!AROSAppleCodeWindowContains(address, 1))
        return 0;
    physical_pages(NULL, (uintptr_t)address & ~(uintptr_t)(AROS_APPLE_PAGE_SIZE - 1U),
        &physical, 1);
    return physical != 0 ?
        physical | ((uintptr_t)address & (AROS_APPLE_PAGE_SIZE - 1U)) : 0;
}
