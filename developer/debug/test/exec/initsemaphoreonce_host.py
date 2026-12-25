#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER.
# Licensed under the AROS Public License (APL), version 1.1.
"""Run the production once body with a shared gate and racing host tasks."""
from pathlib import Path
import subprocess
import tempfile
root=Path(__file__).resolve().parents[4]
text=(root/'rom/exec/initsemaphoreonce.c').read_text()
body=text.split('AROS_LIBFUNC_INIT',1)[1].split('AROS_LIBFUNC_EXIT',1)[0]
prefix=r"""
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdatomic.h>
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#ifdef ULONG_ALIGN
typedef uint32_t ULONG __attribute__((aligned(ULONG_ALIGN)));
#else
typedef uint32_t ULONG;
#endif
typedef uintptr_t IPTR; typedef int BOOL;
/* m68k aligns to two bytes: the state words of the pthread objects lie at 2 modulo 4 there. */
#pragma pack(push,2)
struct m68k_node {uint32_t succ,pred;uint8_t type;int8_t pri;uint32_t name;};
struct m68k_sem {struct m68k_node link;int16_t nest;uint32_t waitqueue[3],multiplelink[3],owner;int16_t queue;};
struct m68k_cond {int32_t clock;struct m68k_sem sem;uint32_t waiters[3];};
struct m68k_rwlock {struct m68k_sem sem;};
struct m68k_mutex {int32_t kind;struct m68k_sem sem;int32_t incond;uint32_t initialized;};
#pragma pack(pop)
_Static_assert(offsetof(struct m68k_cond,sem.link.name)%4==2,"m68k condition state word");
_Static_assert(offsetof(struct m68k_rwlock,sem.link.name)%4==2,"m68k read-write lock state word");
_Static_assert(offsetof(struct m68k_mutex,initialized)%4==2,"m68k mutex state word");
#define TRUE 1
#define FALSE 0
#define SSINITF_TRY 1
struct SignalSemaphore {atomic_int calls; atomic_int ready;};
struct Private {struct SignalSemaphore SemaphoreInitSem;} base;
static void *SysBase;
#define PrivExecBase(p) (&base)
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static void ObtainSemaphore(struct SignalSemaphore *s) {assert(s==&base.SemaphoreInitSem);assert(!pthread_mutex_lock(&gate));}
static BOOL AttemptSemaphore(struct SignalSemaphore *s) {assert(s==&base.SemaphoreInitSem);return !pthread_mutex_trylock(&gate);}
static void ReleaseSemaphore(struct SignalSemaphore *s) {assert(s==&base.SemaphoreInitSem);assert(!pthread_mutex_unlock(&gate));}
static void InitSemaphore(struct SignalSemaphore *s) {atomic_fetch_add(&s->calls,1);usleep(1000);atomic_store(&s->ready,1);}
static BOOL actual(struct SignalSemaphore *sigSem, ULONG *state, ULONG flags) {
"""
suffix=r"""
}
static struct SignalSemaphore shared;
static ULONG published;
static atomic_int go;
static void *worker(void *unused) {
    (void)unused;
    while (!atomic_load(&go)) sched_yield();
    for (int i=0;i<100;i++) {
        assert(actual(&shared,&published,0));
        assert(atomic_load(&shared.ready)==1);
    }
    return NULL;
}
int main(void) {
    (void)SysBase;
    ULONG state=0;struct SignalSemaphore sem={0};
    assert(!actual(NULL,&state,0));assert(!actual(&sem,NULL,0));
    assert(!actual(&sem,&state,2));state=2;assert(!actual(&sem,&state,0));state=0;
    unsigned char storage[12];
    ULONG *unaligned=(ULONG *)(((uintptr_t)storage+3u)&~(uintptr_t)3u);
    assert(!actual(&sem,(ULONG *)((char *)unaligned+1),0));
    /* at 2 modulo 4: accepted exactly where a ULONG may lie there, and then initialized */
    ULONG *halfway=(ULONG *)((char *)unaligned+2);struct SignalSemaphore half={0};
    memset(storage,0,sizeof(storage));
    assert(actual(&half,halfway,0)==(__alignof__(ULONG)<=2));
    assert(atomic_load(&half.calls)==(__alignof__(ULONG)<=2));
    assert(!actual(&half,(ULONG *)((char *)halfway+1),0));
    assert(!pthread_mutex_lock(&gate));
    assert(!actual(&sem,&state,SSINITF_TRY));
    assert(state==0&&atomic_load(&sem.calls)==0);
    state=1;assert(actual(&sem,&state,SSINITF_TRY));
    assert(!pthread_mutex_unlock(&gate));
    pthread_t tasks[16];
    for(int i=0;i<16;i++)assert(!pthread_create(&tasks[i],NULL,worker,NULL));
    atomic_store(&go,1);
    for(int i=0;i<16;i++)assert(!pthread_join(tasks[i],NULL));
    assert(published==1&&atomic_load(&shared.calls)==1);
    printf("InitSemaphoreOnce actual body PASS ULONG alignment %d: 16 racing clients, 1600 calls, one init; invalid state and nonblocking busy gate refused\n",(int)__alignof__(ULONG));
}
"""
with tempfile.TemporaryDirectory(prefix='semaphore-once-') as d:
    p=Path(d);(p/'fixture.c').write_text(prefix+body+suffix)
    # the host's ULONG, then one aligned as on m68k; the host compiler warns that it is slow there
    for name,define in (('fixture',[]),('fixture-align2',['-DULONG_ALIGN=2','-Wno-atomic-alignment'])):
        subprocess.run(['clang','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-pthread']+define+[str(p/'fixture.c'),'-o',str(p/name)],check=True)
        subprocess.run([str(p/name)],check=True,timeout=15)
