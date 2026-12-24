#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Run the Apple protection loop and descriptor engine on synthetic window leaves."""
from pathlib import Path
import subprocess
import tempfile

arch = Path(__file__).resolve().parents[5] / "arch"
kernel = arch / "aarch64-apple/kernel"
engine = arch / "aarch64-all/kernel"
source = (kernel / "setprotection.c").read_text()
body = source[source.index("struct AROSAppleRXBatch AROSAppleRXBatchControl"):
              source.index("AROS_LH3I(void, KrnSetProtection,")]
body = body.replace("#endif", "", 1)
window = (kernel / "code_window.c").read_text()
a = window.index("int AROSAppleCodeWindowContains(")
contains = window[a:window.index("\n}", a)+2]
# Replace only privileged assembly and cache operations. Keep the actual walk.
invalidate = body[body.index("static void invalidate_translation("):
                  body.index("static void synchronize_code_page(")]
invalidate = invalidate.replace(
    '__asm__ volatile("dsb ishst; tlbi vaae1is,%0; dsb ish; isb" :: "r"(va) : "memory");',
    'assert(held && locked && va == (base >> 12) + invalidations / 4); ++narrow; ++invalidations;')
invalidate = invalidate.replace(
    '__asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory");',
    'assert(locked && (held || in_place())); ++invalidations;')
body = body.replace('__asm__ volatile("yield" ::: "memory");', 'assert(!held && !locked);')
body = body[:body.index("static void clean_descriptors(")] + r"""
static void clean_descriptors(void *c,const void *slot,size_t n) {
    assert(c && slot && locked);
    if(held)assert(n==8);else{assert(n>=8 && n%8==0);cleaned+=n/8;}
}
""" + invalidate + r"""
static void synchronize_code_page(void *c,uint64_t p,size_t n) {
    assert(!!c==!!held && p==base+syncs*4096 && (held ? n==4096 : n && n<=64*4096));
    /* Never while a stale translation may still allow writing. */
    if(!held)assert(invalidations==1);
    for(;n;n-=4096){
        uint64_t v=leaf[origin+syncs++];
        assert((v&(PXN|UXN|AP_RO))==(PXN|UXN|AP_RO));
    }
}
""" + body[body.index("static uintptr_t protect_operation("):]
for register, variable, value in [("ttbr0_el1","ttbr0","(uintptr_t)tables"),
                                  ("ttbr0_el1","root","(uintptr_t)tables"),
                                  ("tcr_el1","tcr","TCR")]:
    body = body.replace(f'__asm__ volatile("mrs %0, {register}" : "=r"({variable}));',
                        f'{variable}={value};')
assert "__asm__" not in body
pre = r"""
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "rxbatch.h"
#include "code_window.h"
#include "setprotection.c"
#define leaf mapping_leaf
#include "mapping.c"
#undef leaf
#define AF (UINT64_C(1)<<10)
#define TCR (UINT64_C(16)|(UINT64_C(5)<<32)) /* 48-bit addresses, 4 KiB pages */
#define __AROSEXEC_SMP__ 1
#define MAP_Readable 0x100
#define MAP_Writable 0x200
#define MAP_Executable 0x400
#define MAP_Supervisor 0x800
#define RX (MAP_Readable|MAP_Executable)
#define AROS_APPLE_PAGE_SIZE 4096UL
#define AROS_APPLE_JIT_NONE 0
#define AROSAppleJitMode() 0
#define AROSAppleCodeWindowCommit(o,p,n) (-1)
#define AROSAppleCodeWindowDecommit(o,p,n) 0
#define AROSApplePageArenaContains(p) arena
#define AROSAppleRestrictedDataAliasesMatch(p,t,f) 0
#define AROSAppleRestrictedProtectAliasesLocked(p,t,f) 1
#define AROSApplePageTableAllocate(n) (assert(0),(void*)0)
#define AROSApplePageFreeRaw(p,n) assert(0)
#define AROSAppleRuntimeSupervisor(fn) (assert(locked),fn())
#define AROSAppleRuntimeLocal() (&local)
typedef struct {int ThisTask,IDNestCnt,TDNestCnt;} tls_t;
static tls_t tls;
static struct AROSAppleRuntimeLocal {unsigned interrupt_depth; tls_t *exec_tls;} local;
static unsigned narrow,saved,stalled,cleaned;
static int in_place(void);
static _Alignas(4096) uint64_t tables[3][512], leaf[1024];
static uint64_t base,clock_us;
static unsigned locked,held,stops,fail_at,origin,syncs,invalidations,aliases,records,arena;
static int AROSApplePageMapLock;
static uint64_t AROSAppleSMPTimeUS(void){assert(!locked && !held);return stalled?0:++clock_us;}
static uint64_t AROSApplePageMapAcquire(void){assert(!locked);locked=1;return saved;}
static void AROSAppleMemoryLockRelease(int *p,uint64_t s){
    assert(locked && !held && p==&AROSApplePageMapLock && s==saved);locked=0;
}
static uint64_t AROSApplePageMutationBegin(void){
    assert(locked && !held);if(++stops==fail_at)return 0;held=1;return 9;
}
static void AROSApplePageMutationEnd(uint64_t t){assert(locked && held && t==9);held=0;}
static void AROSApplePageAllocatorRecordProtection(unsigned f){assert(f && !locked);++records;}
static int AROSAppleRestrictedProtectAliases(uintptr_t p,uint64_t t,unsigned f){
    assert(held && t==TCR && f && p==base+aliases*4096);++aliases;return 1;
}
"""
post = r"""
#define control AROSAppleRXBatchControl
/* Whole TLB: only once all pages are sealed, or all are executable. */
static int in_place(void) {
    uint64_t want=invalidations ? 0 : (PXN|UXN);
    for(unsigned i=0;i<257;++i)if((leaf[origin+i]&(PXN|UXN|AP_RO))!=(AP_RO|want))return 0;
    return 1;
}
static void reset(unsigned mode) {
    memset(tables,0,sizeof tables);
    origin=505; /* batch crosses a 2 MiB table boundary */
    base=AROS_APPLE_CODE_WINDOW_BASE+origin*4096;
    tables[0][base>>39]=(uintptr_t)tables[1]|3;
    tables[1][0]=(uintptr_t)tables[2]|3;
    tables[2][0]=(uintptr_t)leaf|3;
    tables[2][1]=(uintptr_t)(leaf+512)|3;
    for(unsigned i=0;i<1024;++i) leaf[i]=((i+1)*4096)|3|AF|AP_USER|PXN|UXN;
    locked=held=stops=fail_at=syncs=invalidations=aliases=records=arena=cleaned=0;
    local.exec_tls=&tls;
    tls=(tls_t){1,-1,-1};
    saved=0x80; /* native FIQ enabled */
    stalled=narrow=control.gaps=0;
    control.policy=mode | (27U << 4);
    control.ranges=control.pages=control.rendezvous=control.failures=control.elapsed_us=0;
}
int main(void) {
    assert(control.policy==AROS_RX_MASK);
    for(unsigned mode=0;mode<8;++mode) {
        if(mode==4 || mode==6)continue;
        reset(mode);
        assert(AROSApplePageProtect((void *)(base+1),256*4096,RX));
        assert(stops==((mode&1)?17:257) && stops==control.rendezvous);
        assert(!held && !locked && syncs==257 && aliases==257 && invalidations==4*257);
        assert(records==1 && control.pages==257 && control.ranges==1);
        assert(narrow==((mode&2)?4*257:0));
        assert(control.gaps==((mode&4)?16:0));
        assert(control.elapsed_us==1+control.gaps*13 && !control.failures);
        for(unsigned i=0;i<1024;++i) {
            uint64_t perms=(i>=origin && i<origin+257)?AP_RO:(PXN|UXN);
            assert(leaf[i]==(((i+1)*4096)|3|AF|AP_USER|perms));
        }
    }
    /* In place: nobody is stopped, two invalidations for the whole program. */
    reset(15);
    assert(AROSApplePageProtect((void *)(base+1),256*4096,RX));
    assert(!stops && !control.rendezvous && !control.gaps && !aliases && !narrow);
    assert(syncs==257 && invalidations==2 && cleaned==2*257 && !held && !locked);
    assert(records==1 && control.pages==257 && control.ranges==1 && !control.failures);
    for(unsigned i=0;i<1024;++i) {
        uint64_t perms=(i>=origin && i<origin+257)?AP_RO:(PXN|UXN);
        assert(leaf[i]==(((i+1)*4096)|3|AF|AP_USER|perms));
    }
    /* A page in another state: the whole range goes the old way. */
    for(unsigned odd=0;odd<257;odd+=64) {
        reset(AROS_RX_PUBLISH|AROS_RX_GROUP);leaf[origin+odd]=(leaf[origin+odd]&~(PXN|UXN))|AP_RO;
        assert(AROSApplePageProtect((void *)base,257*4096,RX));
        assert(stops==17 && syncs==257 && invalidations>=257 && records==1);
        for(unsigned i=0;i<257;++i) assert(leaf[origin+i]==(((origin+i+1)*4096)|3|AF|AP_USER|AP_RO));
    }
    reset(AROS_RX_PUBLISH|AROS_RX_GROUP);leaf[origin+19]=0;
    assert(!AROSApplePageProtect((void *)base,256*4096,RX));
    assert(!locked && !held && !records && control.failures==1);
    for(unsigned guard=0;guard<6;++guard) {
        reset(7);
        switch(guard){
        case 0: saved=0xc0;break;
        case 1: tls.IDNestCnt=0;break;
        case 2: tls.TDNestCnt=0;break;
        case 3: tls.ThisTask=0;break;
        case 4: local.exec_tls=NULL;break;
        case 5: stalled=1;break;
        }
        assert(AROSApplePageProtect((void *)base,256*4096,RX));
        assert(stops==16 && !control.gaps && !held && !locked);
    }
    struct AppleProtectionOperation op={.leaf_only=1};
    assert(!take_table(&op,12) && !op.leaf_only && op.needs_tables);
    reset(7);fail_at=2;
    assert(!AROSApplePageProtect((void *)base,256*4096,RX));
    assert(!locked && !held && !records && syncs==16 && control.failures==1);
    reset(7);leaf[origin+19]=0;
    assert(!AROSApplePageProtect((void *)base,256*4096,RX));
    assert(!locked && !held && !records && syncs==19 && aliases==19 && control.failures==1);
    reset(7);assert(AROSApplePageProtect((void *)base,255*4096,RX));
    assert(stops==255 && !narrow && !control.ranges);
    reset(7);assert(AROSApplePageProtect((void *)base,256*4096,RX|MAP_Supervisor));
    assert(stops==256 && !narrow && !control.ranges);
    reset(7);assert(!AROSApplePageProtect((void *)base,256*4096,RX|MAP_Writable));
    assert(!stops && !control.ranges);
    reset(7);arena=1;
    tables[0][0]=tables[0][base>>39];base=origin*4096;
    assert(AROSApplePageProtect((void *)base,256*4096,RX));
    assert(stops==4 && !narrow && !control.ranges);
    /* What a commit has just mapped is readable and writable already. */
    const uint64_t rw=3|AF|AP_USER|PXN|UXN;
    reset(7);
    assert(AROSApplePageProtect((void *)base,257*4096,MAP_Readable|MAP_Writable));
    assert(!stops && !invalidations && !aliases && records==1 && !held && !locked);
    for(unsigned i=0;i<1024;++i) assert(leaf[i]==(((i+1)*4096)|rw));
    /* One page that differs costs one stop, wherever it is. */
    for(unsigned odd=0;odd<257;odd+=(odd==63 ? 1 : 63)) {
        reset(7);leaf[origin+odd]|=AP_RO;
        aliases=odd; /* the one page the engine may visit */
        assert(AROSApplePageProtect((void *)base,257*4096,MAP_Readable|MAP_Writable));
        assert(stops==1 && aliases==odd+1 && records==1 && !held && !locked);
        for(unsigned i=0;i<1024;++i) assert(leaf[i]==(((i+1)*4096)|rw));
    }
    /* A page that leaves execution or loses writing changes, one by one. */
    reset(7);
    assert(AROSApplePageProtect((void *)base,65*4096,MAP_Readable));
    assert(stops==65 && aliases==65);
    for(unsigned i=0;i<65;++i) assert(leaf[origin+i]==(((origin+i+1)*4096)|rw|AP_RO));
    reset(7);leaf[origin+3]=0;
    assert(!AROSApplePageProtect((void *)base,8*4096,MAP_Readable|MAP_Writable));
    assert(!records && !held && !locked);
    puts("PASS data pages already as asked: no stop, one stop per page that differs");
    puts("PASS 257 RX pages, 7 modes, 257, 17 and no stops, TLB addresses, gap guards, failures and scope");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "check.c"
    path.write_text(pre + contains + "\n" + body + post)
    exe = path.with_suffix("")
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined",
                    "-I", engine, "-I", kernel, path, "-o", exe], check=True)
    subprocess.run([exe], check=True, cwd=tmp)
