/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 * Disposable volume probe. Drives fault admission explicitly. No exception
 * vector is installed. The DOS worker and the page protections are real.
 */
#include "file_pager.h"
#include "pager_io.h"
#include <aros/kernel.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/kernel.h>
#include <proto/exec.h>
#include <string.h>
#include <pthread.h>

enum { PAGE = 4096 };
static KRN_PageProtect protect;
static unsigned char *view;
static int allocate(void *ctx, size_t n, struct KrnPagerPage *page)
{
    APTR KernelBase = OpenResource("kernel.resource");
    (void)ctx;
    if (n != PAGE || !protect(view, PAGE, MAP_Readable | MAP_Writable)) return 0;
    page->physical = (uintptr_t)KrnVirtualToPhysical(view);
    page->alias = view;
    return 1;
}
static void release(void *ctx, struct KrnPagerPage *page, size_t n)
{
    (void)ctx;
    protect(page->alias, n, 0);
}
static int install(void *ctx, uintptr_t va, uintptr_t physical, unsigned prot)
{
    APTR KernelBase = OpenResource("kernel.resource");
    (void)ctx;
    return va == (uintptr_t)view && (uintptr_t)KrnVirtualToPhysical(view) == physical &&
        prot == KMAP_READ && protect(view, PAGE, MAP_Readable);
}
static int remove_page(void *ctx, uintptr_t va, uintptr_t physical)
{
    (void)ctx;
    (void)physical;
    return va == (uintptr_t)view && protect(view, PAGE, 0);
}

struct Work {
    struct KrnFilePagerJob job;
    struct KrnPagerOps io;
    struct KrnPagerPage temp;
    enum KrnPagerResult result;
};

static void *run_worker(void *arg)
{
    struct Work *work = arg;
    work->result = KrnFilePagerFill(&work->job, &work->io, &work->temp);
    return NULL;
}

#define CHECK(x) do { if (!(x)) { Printf("PAGER FAIL line %ld error %ld\n", \
    (LONG)__LINE__, IoErr()); goto done; } } while (0)
int main(int argc, char **argv)
{
    APTR KernelBase = OpenResource("kernel.resource");
    BPTR initial = BNULL, retained = BNULL;
    const struct KrnMappingOps ops = {NULL, install, remove_page};
    struct Work work = {.io = {&retained, allocate, release, DosPagerReadAt, NULL}};
    pthread_t thread;
    struct KrnMappingDomain domain;
    struct KrnMappingDomainMember member = {0};
    struct KrnMappingDomainPin pin = {0};
    struct KrnMappingObject m;
    struct KrnMappingPage page;
    struct KrnMappingRequest req;
    struct KrnFilePagerSlot slot[1] = {0};
    struct KrnFilePager q = {slot, 1, 0, 5};
    enum KrnMappingFaultResult result;
    int rc = RETURN_FAIL;
    CHECK(argc == 2 && KernelBase);
    protect = (KRN_PageProtect)KrnGetSystemAttr(KATTR_PageProtect);
    CHECK(protect && (intptr_t)protect != -1);
    /* The fixture created a file containing exactly "hello". */
    CHECK((initial = Open(argv[1], MODE_OLDFILE)));
    CHECK((retained = DosPagerRetain(initial)));
    Close(initial);
    initial = BNULL;
    CHECK((view = KrnAllocPages(NULL, PAGE, MEMF_PUBLIC | MEMF_RESERVE)));
    KrnMappingDomainInitialize(&domain);
    CHECK(KrnMappingDomainJoin(&domain, &member, &member));
    CHECK(KrnMappingDomainRetainMapping(&domain, &pin));
    CHECK(KrnMappingInitialize(&m, (uintptr_t)view, PAGE, PAGE, 0, KMAP_READ,
        0, &pin, &page, 1));
    CHECK(KrnFilePagerFault(&q, &pin, &m, m.start, KMAP_READ, 1, &req, &ops, &result));
    CHECK(result == KMAP_FAULT_QUEUE && KrnFilePagerTake(&q, &work.job));
    CHECK(!pthread_create(&thread, NULL, run_worker, &work));
    CHECK(!pthread_join(thread, NULL));
    CHECK(work.result == KPAGER_OK);
    CHECK(KrnFilePagerFinish(&q, &work.job, KPAGER_OK, work.temp.physical, &ops) == KFILE_INSTALLED);
    CHECK(KrnFilePagerRetire(&q, &work.job));
    CHECK(!memcmp(view, "hello", 5) && !view[5] && !view[PAGE - 1]);
    CHECK(Seek(retained, 0, OFFSET_CURRENT) == 0);
    CHECK(KrnMappingBeginClose(&m));
    CHECK(KrnMappingReleasePage(&m, 0, &ops) == work.temp.physical);
    CHECK(KrnMappingDomainRelease(&pin) && KrnMappingDomainLeave(&member));
    CHECK(KrnMappingDomainCanReclaim(&domain));
    rc = RETURN_OK;
done:
    if (view) KrnFreePages(view, PAGE);
    if (initial) Close(initial);
    if (retained) Close(retained);
    if (rc == RETURN_OK) Printf("PAGER retained read PASS\n");
    return rc;
}
