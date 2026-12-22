/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "protection.h"
#define AROS_APPLE_PAGE_SIZE 4096U
enum {R_ALLOCATING,R_LIVE,R_REAPING};
struct RestrictedDomain { struct RestrictedDomain *next; unsigned state; uint64_t root; };
static struct RestrictedDomain *restricted_domains;
static unsigned map_lock,rendezvous,coordinator,calls,failed_root,native_fail,native_permissions,native_expected_coordinator;
static unsigned roots[4],policies[4];
static unsigned preflight,query_calls,query_failed_root;
static int AROSApplePageArenaContains(uintptr_t address) { return address>=0x8000 && address<0x10000; }
/* rxbatch.py has the code window */
#define AROSAppleCodeWindowContains(p,n) 0
#define AArch64TranslateResident(o,r,t,v,p) ((void)(o),(void)(r),*(p)=0,0)
static void r_coordinate(void) { assert(map_lock && (rendezvous || preflight) && !coordinator);coordinator=1; }
static void r_uncoordinate(void) { assert(coordinator);coordinator=0; }
static uint64_t *r_resolve(void *c,uint64_t p) { (void)c;(void)p;return NULL; }
static void r_clean(void *c,const void *p,size_t n) { (void)c;(void)p;(void)n; }
static void r_invalidate(void *c) { (void)c; }
static uintptr_t alias_invalidated;
static unsigned invalidations;
static void r_alias_invalidate(void *c);
static void r_alias_invalidate_now(uintptr_t address) {
    assert(coordinator && map_lock && rendezvous);
    ++invalidations;alias_invalidated=address;
}
static void r_alias_sync(void *c,uint64_t a,size_t n) { (void)c;(void)a;(void)n; }
static int AArch64RemapPrivilegedPage(const struct AArch64ProtectionOps *ops,uint64_t root,uint64_t tcr,uint64_t va,uint64_t pa,unsigned policy)
{
    assert(coordinator && map_lock && rendezvous && va==pa && tcr==16 && calls<4);
    assert(ops->allocate && !ops->allocate(NULL,12));
    assert(ops->synchronize==r_alias_sync);
    assert(ops->invalidate==r_alias_invalidate);
    alias_invalidated=0;ops->invalidate(ops->context);
    assert(alias_invalidated==((policy&AARCH64_PROTECT_EXEC)?va:0));
    roots[calls]=root;policies[calls++]=policy;return root!=failed_root;
}
static int AArch64DataPageMatches(const struct AArch64ProtectionOps *ops,uint64_t root,uint64_t tcr,uint64_t va,uint64_t pa,unsigned policy)
{
    assert(preflight && map_lock && !rendezvous && ops->resolve && !ops->allocate);
    assert(tcr==16 && va==pa && (policy==11 || policy==3));
    assert(coordinator==(root!=123));
    ++query_calls;return root!=query_failed_root;
}
struct AppleProtectionOperation { uintptr_t address,end;unsigned permissions; };
static struct AppleProtectionOperation protection_operation;
static uint64_t *resolve_table(void *c,uint64_t p) { return r_resolve(c,p); }
static uint64_t take_table(void *c,unsigned b) { (void)c;(void)b;return 0; }
static void clean_descriptors(void *c,const void *p,size_t n) { r_clean(c,p,n); }
static void invalidate_translation(void *c) { r_invalidate(c); }
static void synchronize_code_page(void *c,uint64_t a,size_t n) { r_alias_sync(c,a,n); }
static int can_split(void *c,uint64_t d) { (void)c;(void)d;return 0; }
int AArch64ProtectPage(const struct AArch64ProtectionOps *ops,uint64_t root,uint64_t tcr,uint64_t address,unsigned permissions)
{
    (void)ops;assert(map_lock && rendezvous && coordinator==native_expected_coordinator && root==123 && tcr==16 && address==protection_operation.address);
    if(native_fail)return 0;native_permissions=permissions;return 1;
}
#define AROS_APPLE_JIT_NONE 0
#define KMAP_JIT_CLASS 15U
static int jit_mode;
static int AROSAppleJitMode(void) { return jit_mode; }
struct RestrictedMemoryOperation { uint64_t handle;uintptr_t address,physical;unsigned operation,protection;void *allocation; };
static void *publication_context;
static int owner_context,AROSApplePageMapLock;
static unsigned forbidden,arrival=1,svc_success=1,svc_calls,missing_context,last_protection;
static void Forbid(void) { assert(!forbidden);forbidden=1; }
static void Permit(void) { assert(forbidden && !map_lock && !rendezvous);forbidden=0; }
static uint64_t AROSApplePageMapAcquire(void) { assert(forbidden && !map_lock && !rendezvous);map_lock=1;return 123; }
static uint64_t AROSApplePageMutationBegin(void) { assert(map_lock && !rendezvous);if (!arrival) return 0;rendezvous=1;return 456; }
static void AROSApplePageMutationEnd(uint64_t token) { assert(token==456 && rendezvous && !publication_context);rendezvous=0; }
static void AROSAppleMemoryLockRelease(int *lock,uint64_t saved) { assert(lock==&AROSApplePageMapLock && saved==123 && map_lock && !rendezvous);map_lock=0; }
static void *r_current(void) { return &owner_context; }
static void *r_context(void *task) { assert(task==&owner_context);return missing_context ? NULL : task; }
static uintptr_t memory_svc(struct RestrictedMemoryOperation *op)
{
    assert(map_lock && rendezvous && publication_context==&owner_context && !coordinator);
    assert(op->operation==3 && op->handle==7 && op->address==0x200000000ULL &&
        (op->protection==5 || op->protection==KMAP_JIT_CLASS));
    last_protection=op->protection;++svc_calls;return svc_success;
}
#include "actual.inc"
int main(void)
{
    struct RestrictedDomain a={.state=R_LIVE,.root=1},b={.state=R_ALLOCATING,.root=2},
        retired={.state=R_REAPING,.root=999},empty={.state=R_ALLOCATING};
    a.next=&b;b.next=&retired;retired.next=&empty;restricted_domains=&a;
    map_lock=rendezvous=1;protection_operation.address=0x8000;
    const unsigned flags[]={29,11,0,47},expected[]={5,3,0,3};
    for(unsigned i=0;i<4;++i){
        calls=invalidations=0;protection_operation.permissions=flags[i];
        assert(protect_one_page() && native_permissions==flags[i] && calls==2);
        assert(roots[0]==1 && roots[1]==2 && policies[0]==expected[i] && policies[1]==expected[i]);
        assert(invalidations==(i==0?2:1));
        assert(!coordinator);
    }
    calls=0;native_fail=1;assert(!protect_one_page() && !calls && !coordinator);native_fail=0;
    calls=0;failed_root=2;protection_operation.permissions=29;
    assert(!protect_one_page() && calls==2 && native_permissions==29 && !coordinator);
    calls=invalidations=0;protection_operation.permissions=11;protection_operation.address=0x8000;
    assert(!protect_one_page() && calls==2 && !coordinator);
    assert(invalidations==1 && alias_invalidated==0x8000);
    calls=0;failed_root=0;assert(protect_one_page() && calls==2);
    calls=0;protection_operation.address=0x20000;
    assert(protect_one_page() && !calls && !coordinator);
    calls=0;native_expected_coordinator=coordinator=1;protection_operation.address=0x8000;
    assert(AROSApplePageProtectArenaLocked(0x8000,1) && calls==2 && coordinator && native_permissions==1);
    calls=0;assert(AROSApplePageProtectArenaLocked(0x8000,3) && calls==2 && coordinator && native_permissions==3);
    calls=0;assert(!AROSApplePageProtectArenaLocked(0x8001,1) && !calls && coordinator);
    assert(!AROSApplePageProtectArenaLocked(0x20000,1) && !calls && coordinator);
    assert(!AROSApplePageProtectArenaLocked(0x8000,5) && !calls && coordinator);
    coordinator=0;
    map_lock=rendezvous=0;
    assert(r_protect_memory(7,0x200000000ULL,5) && svc_calls==1 && !forbidden && !publication_context);
    arrival=0;assert(!r_protect_memory(7,0x200000000ULL,5) && svc_calls==1 && !forbidden);
    arrival=1;svc_success=0;assert(!r_protect_memory(7,0x200000000ULL,5) && svc_calls==2 && !forbidden);
    svc_success=1;missing_context=1;assert(!r_protect_memory(7,0x200000000ULL,5) && svc_calls==2 && !forbidden);
    /* API 34: read+write+execute needs a kernel JIT mode and becomes the JIT class. */
    missing_context=0;assert(!r_protect_memory(7,0x200000000ULL,7) && svc_calls==2 && !forbidden);
    jit_mode=2;assert(r_protect_memory(7,0x200000000ULL,7) && svc_calls==3 && last_protection==KMAP_JIT_CLASS);
    preflight=map_lock=1;rendezvous=0;coordinator=0;query_calls=0;
    protection_operation.address=0x8000;protection_operation.end=0xa000;protection_operation.permissions=11;
    assert(protection_unchanged() && query_calls==6 && !coordinator);
    query_failed_root=2;query_calls=0;protection_operation.address=0x8000;
    assert(!protection_unchanged() && query_calls==3 && !coordinator);
    query_failed_root=123;query_calls=0;
    assert(!protection_unchanged() && query_calls==1 && !coordinator);
    assert(protection_operation.address==0x8000); /* the page that differs */
    query_failed_root=0;query_calls=0;protection_operation.permissions=29;
    assert(!protection_unchanged() && !query_calls && !coordinator);
    protection_operation.permissions=11;protection_operation.address=0x20000;protection_operation.end=0x21000;
    assert(!protection_unchanged() && !query_calls && !coordinator);
    puts("PASS arena alias propagation, partial refusal, retry, retired-root exclusion and unchanged-data preflight");
}
