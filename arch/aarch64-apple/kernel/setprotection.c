/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 *
 * Apple adapter for the generic AArch64 page-protection engine.
 * Mutable arena mappings are pre-split by stage2_mmu.c before MMU enable.
 * Only Device MAIR-index-0 blocks may be split live: normal RAM may contain
 * the very instructions, stack or table aliases doing break-before-make.
 */
#include <aros/apple/runtime.h>
#include <aros/apple/runtime_local.h>
#include <aros/kernel.h>
#include <aros/libcall.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include "kernel_base.h"
#include "page_allocator.h"
#include "restricted.h"
#include <aros/apple/jit.h>
#include "jit_protect.h"
#include "code_window.h"
#include "../../aarch64-all/kernel/protection.h"
#include "../../aarch64-all/kernel/mapping.h"

#if defined(__AROSEXEC_SMP__)
#include "rxbatch.h"
#include "../exec/tls.h"
#include "smp.h"
struct AROSAppleRXBatch AROSAppleRXBatchControl = {
    .version = AROS_RX_BATCH_VERSION, .size = sizeof(struct AROSAppleRXBatch),
    /* Groups of sixteen pages, leaf invalidation, a pause between groups:
     * loading a large program no longer stops the other CPUs page by page. */
    .policy = AROS_RX_GROUP | AROS_RX_LEAF | AROS_RX_GAP | AROS_RX_PUBLISH
};
#endif

struct AppleProtectionOperation {
    uintptr_t address;
    uintptr_t end;
    unsigned permissions;
    uint64_t *tables[2];
    unsigned used;
    unsigned needs_tables;
    unsigned leaf_only;
};
static struct AppleProtectionOperation protection_operation;
/* Debugger-readable counters, serialized by PageMapLock: data preflight
 * batches attempted and unchanged batches that avoided a rendezvous. */
uint64_t AROSAppleProtectionNoopStats[2];

static uint64_t *resolve_table(void *context, uint64_t physical)
{
    (void)context;
    return (uint64_t *)(uintptr_t)physical;
}

static uint64_t take_table(void *context, unsigned page_bits)
{
    struct AppleProtectionOperation *operation = context;
    /* A table replacement covers more than one VA. Never narrow a TLBI
     * for a split, including on an allocating retry. */
    operation->leaf_only = 0;
    if (page_bits != 12 || operation->used == 2)
        return 0;
    if (operation->tables[operation->used] == NULL) {
        operation->needs_tables = 1;
        return 0;
    }
    return (uintptr_t)operation->tables[operation->used++];
}

static int can_split(void *context, uint64_t descriptor)
{
    (void)context;
    /* MAIR is installed by stage2: index 0 is Device-nGnRnE. */
    return ((descriptor >> 2) & 7) == 0;
}

static void clean_descriptors(void *context, const void *address, size_t size)
{
    uint64_t ctr;
    uintptr_t line, cursor, end = (uintptr_t)address + size;
    (void)context;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    line = UINT64_C(4) << ((ctr >> 16) & 15);
    for (cursor = (uintptr_t)address & ~(line - 1); cursor < end; cursor += line)
        __asm__ volatile("dc cvac, %0" :: "r"(cursor) : "memory");
}

static void invalidate_translation(void *context)
{
    const struct AppleProtectionOperation *operation = context;
    if (operation->leaf_only) {
        /* Same VA in all ASIDs and on all peers, as in r_alias_invalidate_now.
         * The generic engine still breaks, remakes and synchronizes each leaf. */
        uint64_t va = (operation->address >> 12) & UINT64_C(0xfffffffffff);
        __asm__ volatile("dsb ishst; tlbi vaae1is,%0; dsb ish; isb" :: "r"(va) : "memory");
    } else {
        __asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory");
    }
}

static void synchronize_code_page(void *context, uint64_t address, size_t size)
{
    uint64_t ctr;
    uintptr_t dline;
    uintptr_t iline;
    uintptr_t cursor;
    uintptr_t end = address + size;

    (void)context;

    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    dline = UINT64_C(4) << ((ctr >> 16) & UINT64_C(0xf));
    iline = UINT64_C(4) << (ctr & UINT64_C(0xf));
    for (cursor = address & ~(dline - 1U); cursor < end; cursor += dline)
        __asm__ volatile("dc cvau, %0" :: "r"(cursor) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    for (cursor = address & ~(iline - 1U); cursor < end; cursor += iline)
        __asm__ volatile("ic ivau, %0" :: "r"(cursor) : "memory");
    __asm__ volatile("dsb ish; isb" ::: "memory");
}

static uintptr_t protect_operation(struct AppleProtectionOperation *operation,uint64_t *tcr_out)
{
    uint64_t ttbr0,tcr;
    const struct AArch64ProtectionOps ops={operation,resolve_table,take_table,clean_descriptors,
        invalidate_translation,synchronize_code_page,can_split};
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
    if (((tcr>>14)&3)!=0) return 0;
    *tcr_out=tcr;
    return AArch64ProtectPage(&ops,ttbr0,tcr,operation->address,operation->permissions);
}
static uintptr_t protect_one_page(void)
{
    uint64_t tcr;
    do {
        if (!protect_operation(&protection_operation,&tcr) ||
            !AROSAppleRestrictedProtectAliases(protection_operation.address,tcr,
                protection_operation.permissions)) return 0;
        protection_operation.address += AROS_APPLE_PAGE_SIZE;
    } while (protection_operation.address < protection_operation.end);
    return 1;
}
/* On 0, operation->address is the first page that is not as asked. */
static uintptr_t protection_unchanged(void)
{
    struct AppleProtectionOperation *operation=&protection_operation;
    const struct AArch64ProtectionOps ops={.resolve=resolve_table};
    uint64_t root,tcr;
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(root));
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
    if ((operation->permissions&~11U) ||
        !(operation->permissions&AARCH64_PROTECT_READ)) return 0;
    for (;operation->address<operation->end;operation->address+=AROS_APPLE_PAGE_SIZE) {
        uintptr_t page=operation->address;
        uint64_t physical=page;
        /* Domains keep aliases of arena pages only (ProtectAliases). */
        int window=AROSAppleCodeWindowContains((const void *)page,AROS_APPLE_PAGE_SIZE);
        if (window ? !AArch64TranslateResident(&ops,root,tcr,page,&physical) :
                !AROSApplePageArenaContains(page)) return 0;
        if (!AArch64DataPageMatches(&ops,root,tcr,page,physical,operation->permissions)) return 0;
        if (!window && !AROSAppleRestrictedDataAliasesMatch(page,tcr,operation->permissions)) return 0;
    }
    return 1;
}
int AROSApplePageProtectArenaLocked(uintptr_t address,unsigned permissions)
{
    if (!AROSApplePageArenaContains(address) || (address&(AROS_APPLE_PAGE_SIZE-1)) ||
        (permissions!=AARCH64_PROTECT_READ && permissions!=(AARCH64_PROTECT_READ|AARCH64_PROTECT_WRITE))) return 0;
    struct AppleProtectionOperation operation={.address=address,.permissions=permissions};
    uint64_t tcr;
    if (!protect_operation(&operation,&tcr)) return 0;
    return AROSAppleRestrictedProtectAliasesLocked(address,tcr,permissions);
}

#if defined(__AROSEXEC_SMP__)
/* Give peers a short run between IPIs. Only the publisher waits, outside
 * PageMapLock and the rendezvous, with preemption and interrupts enabled.
 * Never depend on a working counter for forward progress. */
static int rx_may_pause(uint64_t saved)
{
    /* Inspect this CPU's TLS while pinned by the map lock. Either IRQ
     * (VM) or FIQ (native) may carry the timer. */
    const tls_t *tls = AROSAppleRuntimeLocal()->exec_tls;
    return (saved & 0xc0U) != 0xc0U && tls && tls->ThisTask &&
        tls->IDNestCnt < 0 && tls->TDNestCnt < 0;
}
static unsigned rx_peer_gap(void)
{
    uint64_t start = AROSAppleSMPTimeUS();
    for (unsigned i = 0; i < 2048; ++i) {
        if (AROSAppleSMPTimeUS() - start >= AROS_RX_GAP_US)
            return 1;
        __asm__ volatile("yield" ::: "memory");
    }
    return 0;
}
#endif

#if defined(__AROSEXEC_SMP__)
/* A large program becomes executable: its pages are changed in place, in a few
 * passes over the leaf tables under the map lock, with one invalidation of the
 * TLBs after each pass. Page by page, with a rendezvous for every sixteen, a
 * 225 MB program stopped all processors 3600 times and took 160 ms. The code
 * window has no aliases in restricted domains (ProtectAliases). */
#define PUBLISH_TABLE_PAGES 512U
#define PUBLISH_CODE_PAGES 64U
static enum AArch64PublishStep publish_step;
static uintptr_t publish_pages(void)
{
    const struct AArch64ProtectionOps ops={.context=&protection_operation,
        .resolve=resolve_table,.clean=clean_descriptors};
    uint64_t ttbr0,tcr;
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
    return AArch64PublishPages(&ops,ttbr0,tcr,protection_operation.address,
        protection_operation.end,publish_step);
}
static uintptr_t publish_invalidate(void)
{
    protection_operation.leaf_only=0;
    invalidate_translation(&protection_operation);
    return 1;
}
static uintptr_t publish_code(void)
{
    synchronize_code_page(NULL,protection_operation.address,
        protection_operation.end-protection_operation.address);
    return 1;
}
static uintptr_t publish_pass(uintptr_t (*work)(void),enum AArch64PublishStep step,
    uintptr_t start,uintptr_t end,uintptr_t pages)
{
    uintptr_t done=1;
    while (done && start<end) {
        uintptr_t next=(end-start)/AROS_APPLE_PAGE_SIZE>pages ?
            start+pages*AROS_APPLE_PAGE_SIZE : end;
        uint64_t saved=AROSApplePageMapAcquire();
        protection_operation.address=start;
        protection_operation.end=next;
        publish_step=step;
        done=AROSAppleRuntimeSupervisor(work);
        AROSAppleMemoryLockRelease(&AROSApplePageMapLock,saved);
        start=next;
    }
    return done;
}
/* 0: some page was in another state, and the loop below has to do it all. */
static uintptr_t publish_range(uintptr_t start,uintptr_t end)
{
    return publish_pass(publish_pages,AARCH64_PUBLISH_SEAL,start,end,PUBLISH_TABLE_PAGES) &&
        publish_pass(publish_invalidate,AARCH64_PUBLISH_SEAL,start,start+1,1) &&
        publish_pass(publish_code,AARCH64_PUBLISH_SEAL,start,end,PUBLISH_CODE_PAGES) &&
        publish_pass(publish_pages,AARCH64_PUBLISH_EXECUTE,start,end,PUBLISH_TABLE_PAGES) &&
        publish_pass(publish_invalidate,AARCH64_PUBLISH_EXECUTE,start,start+1,1);
}
#endif

/* Status-bearing internal entry: never release backing after a failed restore.
 * Public KrnSetProtection has a historical void return type. */
int AROSApplePageProtect(void *address, uint32_t length, uint32_t flags)
{
    uintptr_t start, end;
    unsigned permissions = 0;
    if (length == 0 || (uintptr_t)address > UINTPTR_MAX - length ||
        (uintptr_t)address + length > UINTPTR_MAX - (AROS_APPLE_PAGE_SIZE - 1) ||
        AROSAppleRuntimeLocal()->interrupt_depth != 0)
        return 0;
    if (flags & MAP_Readable) permissions |= AARCH64_PROTECT_READ;
    if (flags & MAP_Writable) permissions |= AARCH64_PROTECT_WRITE;
    if (flags & MAP_Executable) permissions |= AARCH64_PROTECT_EXEC;
    if (!(flags & MAP_Supervisor)) {
        permissions |= AARCH64_PROTECT_USER;
        if ((flags & (MAP_Writable | MAP_Executable)) ==
                (MAP_Writable | MAP_Executable)) {
            /* A JIT's pages: see <aros/apple/jit.h>. Refused without a
             * JIT mode; the generic engine refuses W+X anyway. */
            if (AROSAppleJitMode() == AROS_APPLE_JIT_NONE)
                return 0;
            permissions |= AARCH64_PROTECT_JIT;
        } else if (flags & MAP_Executable) {
            /* Native AROS library text is shared by EL0 callers and EL1 callbacks. */
            permissions |= AARCH64_PROTECT_EXEC_BOTH;
        }
    }
    /* A reservation's pages: granting access commits them, removing all
     * access gives them back (MEMF_RESERVE, code_window.c). */
    if ((flags & (MAP_Readable | MAP_Writable | MAP_Executable)) == 0) {
        if (AROSAppleCodeWindowDecommit(&AROSAppleCodeWindowKernelOps,
                address, length))
            return 1;
    } else if (AROSAppleCodeWindowCommit(&AROSAppleCodeWindowKernelOps,
            address, length) == 0)
        return 0;
    start = (uintptr_t)address & ~(AROS_APPLE_PAGE_SIZE - 1);
    end = ((uintptr_t)address + length + AROS_APPLE_PAGE_SIZE - 1) &
        ~(AROS_APPLE_PAGE_SIZE - 1);
#if defined(__AROSEXEC_SMP__)
    /* LoadSeg publishes the entire executable hunk in one call. Window
     * pages already have leaf tables, even across a 2 MiB boundary.
     * Never extend a batch into a device mapping, an arena or a hole
     * outside the window. An unmapped leaf still fails the normal walk. */
    struct AROSAppleRXBatch *rx = &AROSAppleRXBatchControl;
    int measure = flags == (MAP_Readable | MAP_Executable) &&
        length >= 1024U * 1024U &&
        AROSAppleCodeWindowContains((const void *)start, end - start);
    unsigned mode = measure ? __atomic_load_n(&rx->policy, __ATOMIC_ACQUIRE) & AROS_RX_MASK : 0;
    unsigned gaps = 0;
    uint64_t began = measure ? AROSAppleSMPTimeUS() : 0;
    uint64_t stops = 0;
    uintptr_t pages = (end - start) / AROS_APPLE_PAGE_SIZE;
    if ((mode & AROS_RX_PUBLISH) && permissions == (AARCH64_PROTECT_READ |
            AARCH64_PROTECT_EXEC | AARCH64_PROTECT_USER | AARCH64_PROTECT_EXEC_BOTH) &&
            publish_range(start, end))
        start = end;
#endif
    while (start < end) {
        /* Arena leaves are already split. Bound the rendezvous to 64 pages
         * so large releases amortize IPIs without parking peers indefinitely.
         * Device mappings retain their allocating, one-page retry path. */
        uintptr_t batch_end = start + AROS_APPLE_PAGE_SIZE;
#if defined(__AROSEXEC_SMP__)
        if (mode & AROS_RX_GROUP) {
            uintptr_t span = AROS_RX_BATCH_PAGES * AROS_APPLE_PAGE_SIZE;
            batch_end = end - start < span ? end : start + span;
        } else
#endif
        if (AROSApplePageArenaContains(start))
            while (batch_end < end && batch_end - start < 64 * AROS_APPLE_PAGE_SIZE &&
                    AROSApplePageArenaContains(batch_end))
                batch_end += AROS_APPLE_PAGE_SIZE;
        /* The pages a commit has just backed are readable and writable
         * already: look at 64 of them at once. The first that differs is
         * changed, alone, under a rendezvous, and the look goes on. */
        else if (!(permissions & ~11U) && (permissions & AARCH64_PROTECT_READ) &&
                AROSAppleCodeWindowContains((const void *)start, end - start))
            batch_end = end - start < 64 * AROS_APPLE_PAGE_SIZE ? end :
                start + 64 * AROS_APPLE_PAGE_SIZE;
        uint64_t *tables[2] = { NULL, NULL };
        unsigned attempt, used = 0, needs_tables = 0, index;
        uintptr_t done = 0;
#if defined(__AROSEXEC_SMP__)
        int pause = 0;
#endif
        for (attempt = 0; attempt < 2; ++attempt) {
            /* The map lock serialises every mapping and protection change
             * and the shared argument record; the mutation rendezvous holds
             * every other online CPU outside the tables while the walk
             * breaks and remakes descriptors (the engine's quiescence
             * contract). Without SMP the rendezvous is a no-op. Interrupt-
             * context callers are rejected above. */
            uint64_t saved = AROSApplePageMapAcquire();
            protection_operation.address = start;
            protection_operation.end = batch_end;
            protection_operation.permissions = permissions;
#if defined(__AROSEXEC_SMP__)
            protection_operation.leaf_only = mode & AROS_RX_LEAF;
#endif
            if (!(permissions&~11U) && (permissions&AARCH64_PROTECT_READ)) {
                ++AROSAppleProtectionNoopStats[0];
                if (AROSAppleRuntimeSupervisor(protection_unchanged)) {
                    ++AROSAppleProtectionNoopStats[1];
                    AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
                    done=1;break;
                }
                if (!AROSApplePageArenaContains(start)) {
                    start = protection_operation.address;
                    protection_operation.end = batch_end = start + AROS_APPLE_PAGE_SIZE;
                }
                protection_operation.address = start;
            }
            uint64_t token = AROSApplePageMutationBegin();
            protection_operation.tables[0] = tables[0];
            protection_operation.tables[1] = tables[1];
            protection_operation.used = 0;
            protection_operation.needs_tables = 0;
            done = token ? AROSAppleRuntimeSupervisor(protect_one_page) : 0;
            if (token)
                AROSApplePageMutationEnd(token);
#if defined(__AROSEXEC_SMP__)
            stops += token != 0;
            if (batch_end < end && (mode & AROS_RX_GAP) && (mode & AROS_RX_GROUP))
                pause = rx_may_pause(saved);
#endif
            used = protection_operation.used;
            needs_tables = protection_operation.needs_tables;
            protection_operation.tables[0] = NULL;
            protection_operation.tables[1] = NULL;
            AROSAppleMemoryLockRelease(&AROSApplePageMapLock, saved);
            if (done || !needs_tables || attempt != 0)
                break;
            /* Arena leaves take no allocation at all, even when full. */
            tables[0] = AROSApplePageTableAllocate(AROS_APPLE_PAGE_SIZE);
            tables[1] = AROSApplePageTableAllocate(AROS_APPLE_PAGE_SIZE);
            if (!tables[0] || !tables[1])
                break;
        }
        for (index = used; index < 2; ++index)
            if (tables[index])
                AROSApplePageFreeRaw(tables[index], AROS_APPLE_PAGE_SIZE);
        if (!done) {
#if defined(__AROSEXEC_SMP__)
            if (measure)
                __atomic_fetch_add(&rx->failures, 1, __ATOMIC_RELAXED);
#endif
            return 0;
        }
        start = batch_end;
#if defined(__AROSEXEC_SMP__)
        if (pause)
            gaps += rx_peer_gap();
#endif
    }
#if defined(__AROSEXEC_SMP__)
    if (measure) {
        uint64_t elapsed = AROSAppleSMPTimeUS() - began;
        __atomic_fetch_add(&rx->pages, pages, __ATOMIC_RELAXED);
        __atomic_fetch_add(&rx->rendezvous, stops, __ATOMIC_RELAXED);
        __atomic_fetch_add(&rx->elapsed_us, elapsed, __ATOMIC_RELAXED);
        __atomic_fetch_add(&rx->gaps, gaps, __ATOMIC_RELAXED);
        __atomic_fetch_add(&rx->ranges, 1, __ATOMIC_RELEASE);
    }
#endif
    AROSApplePageAllocatorRecordProtection(flags);
    return 1;
}

AROS_LH3I(void, KrnSetProtection,
    AROS_LHA(void *, address, A0),
    AROS_LHA(uint32_t, length, D0),
    AROS_LHA(KRN_MapAttr, flags, D1),
    struct KernelBase *, KernelBase, 21, Kernel)
{
    AROS_LIBFUNC_INIT
    (void)KernelBase;
    (void)AROSApplePageProtect(address, length, (uint32_t)flags);
    AROS_LIBFUNC_EXIT
}

/* Build the shared engine in this adapter's translation unit. This avoids
 * competing architecture overrides named setprotection in MetaMake and keeps
 * hosted AArch64's host-specific backend selected. */
#include "../../aarch64-all/kernel/setprotection.c"
