/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#include "shared_file.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096, BASE = 0x10000, PHYS = 0x80000 };
static unsigned writable[3], fault_on;
static int install(void *ctx, uintptr_t va, uintptr_t pa, unsigned prot)
{
    size_t index = (va - BASE) / (4 * PAGE);
    (void)ctx;
    assert(index < 3 && pa == PHYS);
    if (fault_on && !--fault_on) return 0;
    writable[index] = prot & KMAP_WRITE;
    return 1;
}
static int remove_alias(void *ctx, uintptr_t va, uintptr_t pa)
{
    return install(ctx, va, pa, 0);
}

int main(void)
{
    struct KrnMappingDomain domain;
    struct KrnMappingDomainMember member = {0};
    struct KrnMappingDomainPin pin[3] = {0};
    struct KrnMappingObject m[3];
    struct KrnMappingPage pages[3][2];
    struct KrnFilePagerSlot slots[2] = {0};
    struct KrnSharedFile f = {.pager = {slots, 2, 0, 3 * PAGE}};
    struct KrnSharedView v[3] = {0};
    struct KrnSharedFreeze frozen[3];
    struct KrnMappingRequest req;
    struct KrnFilePagerJob job;
    const struct KrnMappingOps ops = {NULL, install, remove_alias};
    enum KrnMappingFaultResult result;
    uintptr_t released;
    unsigned char frame[PAGE] = {0};
    KrnMappingDomainInitialize(&domain);
    assert(KrnMappingDomainJoin(&domain, &member, &member));
    for (unsigned i = 0; i < 3; ++i) {
        assert(KrnMappingDomainRetainMapping(&domain, &pin[i]));
        assert(KrnMappingInitialize(&m[i], BASE + i * 4 * PAGE, 2 * PAGE, PAGE,
            i ? PAGE : 0, KMAP_READ | KMAP_WRITE, 1, &pin[i], pages[i], 2));
        assert(KrnSharedBind(&f, &v[i], &m[i]));
        assert(!KrnSharedBind(&f, &v[i], &m[i]));
    }
#define FAULT(i, access, decision) do { \
    assert(KrnSharedFault(&f, &v[i], m[i].start + ((i) ? 0 : PAGE), access, \
        1, &req, &ops, &result)); assert(result == decision); } while (0)
#define FREEZE(capacity) KrnSharedFreezeRange(&f, PAGE, PAGE, frozen, capacity, &ops)
    FAULT(0, KMAP_READ, KMAP_FAULT_QUEUE);
    FAULT(1, KMAP_READ, KMAP_FAULT_WAIT);
    assert(req.mapping == &m[0] && req.page == 1 && !FREEZE(3));
    assert(KrnFilePagerTake(&f.pager, &job) && job.offset == PAGE);
    assert(KrnFilePagerFinish(&f.pager, &job, KPAGER_OK, PHYS, &ops) == KFILE_INSTALLED);
    assert(KrnFilePagerRetire(&f.pager, &job));
    FAULT(1, KMAP_READ, KMAP_FAULT_RETRY);
    assert(!KrnFilePagerTake(&f.pager, &job));
    assert(pages[1][0].physical == PHYS && !writable[1]);
    FAULT(0, KMAP_WRITE, KMAP_FAULT_RETRY);
    frame[0] = 17;
    frame[9] = 91;
    assert(!FREEZE(1) && writable[0] && !writable[1]);
    uint64_t first = FREEZE(2);
    assert(first && f.count == 2 && !writable[0]);
    /* Neither the clean alias nor a freshly faulted alias can race the
     * handler during a short merge into the resident frame. */
    FAULT(1, KMAP_WRITE, KMAP_FAULT_WAIT);
    FAULT(2, KMAP_WRITE, KMAP_FAULT_WAIT);
    memcpy(frame + 1, "dos", 3);
    assert(KrnSharedThaw(&f, f.generation, 0, 0));
    assert(frame[0] == 17 && frame[9] == 91 && !memcmp(frame + 1, "dos", 3));
    assert(pages[0][1].state == KMAP_DIRTY && pages[1][0].state == KMAP_CLEAN);
    FAULT(2, KMAP_READ, KMAP_FAULT_RETRY);
    FAULT(1, KMAP_WRITE, KMAP_FAULT_RETRY);
    FAULT(0, KMAP_WRITE, KMAP_FAULT_RETRY);
    assert(writable[0] && writable[1]);
    fault_on = 2;
    assert(!FREEZE(3) && !f.frozen && !f.count);
    assert(!m[0].in_flight && !m[1].in_flight && !m[2].in_flight);
    assert(FREEZE(3) && !writable[0] && !writable[1] && !writable[2]);
    assert(!KrnSharedThaw(&f, first, 1, 0));
    assert(!KrnSharedThaw(&f, f.generation, 1, 5));
    ++frozen[2].request.generation;
    assert(!KrnSharedThaw(&f, f.generation, 1, 0) && m[0].in_flight && m[1].in_flight);
    --frozen[2].request.generation;
    assert(KrnSharedThaw(&f, f.generation, 0, 5) && pages[0][1].error == 5);
    assert(pages[0][1].state == KMAP_DIRTY && pages[1][0].state == KMAP_DIRTY);
    assert(FREEZE(3) && KrnSharedThaw(&f, f.generation, 1, 0));
    assert(!KrnSharedThaw(&f, f.generation, 1, 0) && !pages[0][1].error);
    for (unsigned i = 0; i < 3; ++i) {
        assert(KrnMappingBeginClose(&m[i]));
        assert(!KrnSharedUnbind(&f, &v[i]));
        assert(KrnSharedReleasePage(&f, &v[i], i ? 0 : 1, &ops, &released));
        assert(released == (i == 2 ? PHYS : 0));
        assert(KrnSharedUnbind(&f, &v[i]) && KrnMappingDomainRelease(&pin[i]));
    }
    assert(KrnMappingDomainLeave(&member) && KrnMappingDomainCanReclaim(&domain));
    puts("shared file aliases PASS");
}
