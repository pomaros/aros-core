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
/* Own a fresh directory, so no existing file can be replaced. The
 * retained DOS handle tracks the object, and deliberately counts as an
 * ordinary open for AFS+ delete exclusion. An independent pager handle
 * with open-unlinked semantics needs a separately negotiated contract. */
static int identity(const char *parent)
{
    char dir[256], path[256], moved[256], bytes[5];
    BPTR lock, fh = BNULL, retained = BNULL;
    size_t got;
    int created = 0, original = 0, renamed = 0, rc = RETURN_FAIL;
    CHECK(strlen(parent) < 200);
    strcpy(dir, parent);
    CHECK(AddPart(dir, "pager-test", sizeof(dir)));
    strcpy(path, dir);
    strcpy(moved, dir);
    CHECK(AddPart(path, "old", sizeof(path)) && AddPart(moved, "new", sizeof(moved)));
    CHECK((lock = CreateDir(dir)));
    created = 1;
    UnLock(lock);
    CHECK((fh = Open(path, MODE_NEWFILE)));
    original = 1;
    CHECK(Write(fh, "first", 5) == 5);
    Close(fh);
    CHECK((fh = Open(path, MODE_OLDFILE)));
    CHECK((retained = DosPagerRetain(fh)));
    Close(fh);
    fh = BNULL;
    CHECK(Rename(path, moved));
    original = 0;
    renamed = 1;
    CHECK((fh = Open(path, MODE_NEWFILE)));
    original = 1;
    CHECK(Write(fh, "other", 5) == 5);
    Close(fh);
    fh = BNULL;
    CHECK(DosPagerReadAt(&retained, 0, bytes, 5, &got) && got == 5 &&
        !memcmp(bytes, "first", 5));
    CHECK(!DeleteFile(moved) && IoErr() == ERROR_OBJECT_IN_USE);
    CHECK(DosPagerReadAt(&retained, 1, bytes, 5, &got) && got == 4 &&
        !memcmp(bytes, "irst", 4));
    CHECK(Seek(retained, 0, OFFSET_CURRENT) == 0);
    Close(retained);
    retained = BNULL;
    CHECK(DeleteFile(moved));
    renamed = 0;
    CHECK((fh = Open(path, MODE_OLDFILE)));
    CHECK(Read(fh, bytes, 5) == 5 && !memcmp(bytes, "other", 5));
    rc = RETURN_OK;
done:
    if (fh) Close(fh);
    if (retained) Close(retained);
    if (renamed && !DeleteFile(moved)) rc = RETURN_FAIL;
    if (original && !DeleteFile(path)) rc = RETURN_FAIL;
    if (created && !DeleteFile(dir)) rc = RETURN_FAIL;
    if (rc == RETURN_OK) Printf("PAGER identity PASS\n");
    return rc;
}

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
    CHECK((argc == 2 || argc == 3) && KernelBase);
    if (argc == 3) CHECK(identity(argv[2]) == RETURN_OK);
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
