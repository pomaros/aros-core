/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 * From the repository root, build this test with -Irom/kernel/mapping
 * and rom/kernel/mapping/{file_pager,pager,mapping,domain}.c
 */
#include "file_pager.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { BASE = 0x10000, PAGE = 4096 };
static unsigned char alias[PAGE];
static int installed, allocated, worker, reads;
static int allocate(void *ctx, size_t n, struct KrnPagerPage *page)
{
    (void)ctx;
    assert(worker && !allocated && n == PAGE);
    allocated = 1;
    *page = (struct KrnPagerPage){PAGE, alias};
    return 1;
}
static void release(void *ctx, struct KrnPagerPage *page, size_t n)
{
    (void)ctx;
    assert(worker && allocated && n == PAGE && page->alias == alias);
    allocated = 0;
}
static int read_at(void *ctx, uint64_t pos, void *out, size_t n, size_t *got)
{
    (void)ctx;
    assert(worker && pos >= PAGE && pos < PAGE + 3 && n);
    *got = 1;
    *(char *)out = "abc"[pos - PAGE];
    ++reads;
    return 1;
}
static int install(void *ctx, uintptr_t va, uintptr_t pa, unsigned prot)
{
    (void)ctx;
    assert(!worker && va == BASE && pa == PAGE && prot == KMAP_READ);
    ++installed;
    return 1;
}
static int remove_page(void *ctx, uintptr_t va, uintptr_t pa)
{
    (void)ctx;
    assert(installed && va == BASE && pa == PAGE);
    --installed;
    return 1;
}

int main(void)
{
    struct KrnMappingDomain domain;
    struct KrnMappingDomainMember member = {0};
    struct KrnMappingDomainPin pin = {0};
    struct KrnMappingPage pages[2];
    struct KrnMappingObject m;
    struct KrnMappingRequest req;
    struct KrnFilePagerSlot slot[1] = {0};
    struct KrnFilePager q = {slot, 1, 0, PAGE + 3};
    struct KrnFilePagerJob job, previous;
    struct KrnPagerPage tmp;
    const struct KrnMappingOps ops = {NULL, install, remove_page};
    const struct KrnPagerOps io = {NULL, allocate, release, read_at, NULL};
    enum KrnMappingFaultResult result;
    KrnMappingDomainInitialize(&domain);
    assert(KrnMappingDomainJoin(&domain, &member, &member));
    assert(KrnMappingDomainRetainMapping(&domain, &pin));
    assert(KrnMappingInitialize(&m, BASE, PAGE * 2, PAGE, PAGE,
        KMAP_READ | KMAP_WRITE, 1, &pin, pages, 2));
#define FAULT(addr,block) KrnFilePagerFault(&q,&pin,&m,addr,KMAP_READ,block,&req,&ops,&result)
    assert(FAULT(BASE, 0) && result == KMAP_FAULT_FATAL && !pin.requests);
    assert(FAULT(BASE, 1) && result == KMAP_FAULT_QUEUE);
    assert(FAULT(BASE, 1) && result == KMAP_FAULT_WAIT && pin.requests == 1);
    assert(!FAULT(BASE + PAGE, 1) && pages[1].state == KMAP_ABSENT);
    assert(!KrnMappingDomainRelease(&pin) && !reads && !allocated);
    assert(KrnFilePagerTake(&q, &job) && !KrnFilePagerTake(&q, &previous));
    worker = 1;
    assert(KrnFilePagerFill(&job, &io, &tmp) == KPAGER_OK);
    assert(reads == 3 && !memcmp(alias, "abc", 4) && !alias[PAGE - 1]);
    worker = 0;
    KrnFilePagerChanged(&q, PAGE + 1, 1, PAGE + 3);
    assert(KrnFilePagerFinish(&q, &job, KPAGER_OK, tmp.physical, &ops) == KFILE_RETRY);
    assert(!installed && !m.in_flight && pin.requests == 1);
    worker = 1;
    release(NULL, &tmp, PAGE);
    worker = 0;
    assert(KrnFilePagerRetire(&q, &job) && !KrnFilePagerRetire(&q, &job));
    previous = job;
    assert(FAULT(BASE, 1) && result == KMAP_FAULT_QUEUE);
    assert(KrnFilePagerTake(&q, &job));
    assert(KrnFilePagerFinish(&q, &previous, KPAGER_OK, PAGE, &ops) == KFILE_INVALID);
    worker = 1;
    assert(KrnFilePagerFill(&job, &io, &tmp) == KPAGER_OK);
    worker = 0;
    KrnFilePagerChanged(&q, 0, PAGE, PAGE + 3); /* disjoint write */
    assert(KrnFilePagerFinish(&q, &job, KPAGER_OK, tmp.physical, &ops) == KFILE_INSTALLED);
    assert(installed == 1 && KrnFilePagerRetire(&q, &job));
    assert(FAULT(BASE + PAGE, 1) && result == KMAP_FAULT_QUEUE);
    assert(KrnFilePagerTake(&q, &job));
    worker = 1;
    struct KrnPagerPage eof;
    assert(KrnFilePagerFill(&job, &io, &eof) == KPAGER_TRUNCATED);
    worker = 0;
    KrnFilePagerChanged(&q, 0, 0, PAGE * 3);
    assert(KrnFilePagerFinish(&q, &job, KPAGER_TRUNCATED, 0, &ops) == KFILE_RETRY);
    assert(KrnFilePagerRetire(&q, &job));
    assert(FAULT(BASE + PAGE, 1) && result == KMAP_FAULT_QUEUE);
    assert(KrnFilePagerTake(&q, &job));
    assert(!KrnMappingBeginClose(&m));
    KrnMappingDomainStop(&domain);
    assert(KrnFilePagerFinish(&q, &job, KPAGER_CANCELLED, 0, &ops) == KFILE_CLOSED);
    assert(KrnFilePagerRetire(&q, &job) && KrnMappingBeginClose(&m));
    assert(KrnMappingReleasePage(&m, 0, &ops) == PAGE);
    worker = 1;
    release(NULL, &tmp, PAGE);
    assert(!allocated && !installed && KrnMappingDomainRelease(&pin));
    assert(KrnMappingDomainLeave(&member) && KrnMappingDomainCanReclaim(&domain));
    puts("file pager queue PASS");
    return 0;
}
