#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1
"""End parents and children at the same time with the real Exec_CleanupETask().

The function is taken out of rom/exec/exec_util.c and run by host threads as
CPUs, with real spinlocks and the system's allocator. A grandparent stays; in
every round a parent and its two children end on three threads at once, one
child with NP_NotifyOnDeath. AddressSanitizer sees a list that is left with a
freed ETask in it. Afterwards the grandparent has nothing but the ended child
that told its parent, if that one had gone before. The mutants work without
the lock, or forget to look for the parent under it.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[4]
HOST = r'''
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __AROSEXEC_SMP__ 1
typedef int BOOL; typedef unsigned long ULONG; typedef uintptr_t IPTR; typedef void *APTR;
#define TRUE 1
#define FALSE 0
#define D(x)
enum { TF_ETASK = 1, NT_PROCESS = 13, PRF_NOTIFYONDEATH = 1, SPINLOCK_MODE_WRITE = 1 };
enum { ETASK_RSVD_SLOTID, ETASK_RSVD_SAVEDSLOTS, __TS_FIRSTSLOT = 0 };
#define TASKAFFINITY_ANY ((IPTR)-2)
struct Node { struct Node *ln_Succ, *ln_Pred; int ln_Type; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; };
typedef int spinlock_t;
struct MsgPort { struct List mp_MsgList; spinlock_t mp_SpinLock; struct Task *mp_SigTask; int mp_SigBit; };
struct ETask { struct Node et_Node; struct Task *et_Parent; struct List et_Children; struct MsgPort et_TaskMsgPort;
    void *et_Reserved[2], *et_Result2; };
struct IntETask { struct ETask iet_ETask; spinlock_t iet_TaskLock; void *iet_CpuAffinity, *iet_ChildAffinity, *iet_SpareAffinity; };
struct Task { struct Node tc_Node; int tc_Flags; union { struct ETask *tc_ETask; } tc_UnionETask; };
struct Process { struct Task pr_Task; int pr_Flags; };
struct TaskStorageSave { struct TaskStorageSave *tss_Next; IPTR *tss_Slots; };
struct ExecBase { spinlock_t TaskFamilySpinLock; } base, *SysBase = &base;
#define PrivExecBase(b) (b)
#define IntETask(et) ((struct IntETask *)(et))
#define GetETask(t) (((struct Task *)(t))->tc_Flags & TF_ETASK ? ((struct Task *)(t))->tc_UnionETask.tc_ETask : NULL)
#define NEWLIST(l) do { struct List *_l = (l); _l->lh_TailPred = (struct Node *)_l; _l->lh_Tail = 0; _l->lh_Head = (struct Node *)&_l->lh_Tail; } while (0)
static void add_tail(struct List *l, struct Node *n)
{ n->ln_Succ = (struct Node *)&l->lh_Tail; n->ln_Pred = l->lh_TailPred; l->lh_TailPred->ln_Succ = n; l->lh_TailPred = n; }
static struct Node *unlink_node(struct Node *n)
{ n->ln_Pred->ln_Succ = n->ln_Succ; n->ln_Succ->ln_Pred = n->ln_Pred; return n; }
#define ADDTAIL(l, n) add_tail((l), (struct Node *)(n))
#define REMOVE(n) unlink_node((struct Node *)(n))
#define REMHEAD(l) ((l)->lh_Head->ln_Succ ? unlink_node((l)->lh_Head) : NULL)
static void Disable(void) {} static void Enable(void) {} static void Forbid(void) {} static void Permit(void) {}
#ifndef NO_LOCK
#define EXEC_SPINLOCK_LOCK(l, h, m) do { while (__atomic_exchange_n((l), 1, __ATOMIC_ACQUIRE)) sched_yield(); } while (0)
#define EXEC_SPINLOCK_UNLOCK(l) __atomic_store_n((l), 0, __ATOMIC_RELEASE)
#else
#define EXEC_SPINLOCK_LOCK(l, h, m) ((void)(l))
#define EXEC_SPINLOCK_UNLOCK(l) ((void)(l))
#endif
@LOCK@
#define FreeMem(p, n) free(p)
#define KrnFreeCPUMask(m) free(m)
#define ExpungeETask(e) free(e)
#define Exec_UnregisterTask(t, s) ((void)(t))
#define WakeBegin(t) ((struct Task **)(t))
#define WakeEnd(h) ((void)(h))
static struct Process elder, *parent, *child[2];
static int signals;
static void Signal(struct Task *t, ULONG set) { (void)t; assert(set == 1UL << 4); __atomic_add_fetch(&signals, 1, __ATOMIC_RELAXED); }
void
@CLEANUP@
static struct Process *born(struct Process *p, struct Process *from, int notify)
{
    struct IntETask *iet = calloc(1, sizeof(*iet));
    if (!p) p = calloc(1, sizeof(*p));
    p->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    p->pr_Task.tc_Flags = TF_ETASK;
    p->pr_Task.tc_UnionETask.tc_ETask = &iet->iet_ETask;
    p->pr_Flags = notify ? PRF_NOTIFYONDEATH : 0;
    NEWLIST(&iet->iet_ETask.et_Children);
    NEWLIST(&iet->iet_ETask.et_TaskMsgPort.mp_MsgList);
    iet->iet_ETask.et_TaskMsgPort.mp_SigTask = &p->pr_Task;
    iet->iet_ETask.et_TaskMsgPort.mp_SigBit = 4;
    iet->iet_ETask.et_Parent = from ? &from->pr_Task : NULL;
    if (from) ADDTAIL(&GetETask(&from->pr_Task)->et_Children, iet);
    return p;
}
static pthread_barrier_t_ *unused;
/* Spin, but let a loaded host run the others */
static void rest(unsigned *n) { if (++*n > 2000) sched_yield(); }
static unsigned round_no, ready, done;
static void die(struct Process *p) { Exec_CleanupETask(&p->pr_Task, SysBase); free(p); }
static void *cpu(void *arg)
{
    unsigned me = (unsigned)(uintptr_t)arg, seen = 0;
    for (;;) {
        unsigned now, n = 0;
        while ((now = __atomic_load_n(&round_no, __ATOMIC_ACQUIRE)) == seen) rest(&n);
        n = 0;
        if (now == ~0U) return NULL;
        seen = now;
        __atomic_add_fetch(&ready, 1, __ATOMIC_ACQ_REL);
        while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != 3) rest(&n);
        for (volatile unsigned spin = (now * 7 + me * 13) % 40; spin; spin--) ;
        die(me == 2 ? parent : child[me]);
        __atomic_add_fetch(&done, 1, __ATOMIC_ACQ_REL);
    }
}
int main(void)
{
    pthread_t t[3];
    struct ETask *left;
    unsigned early = 0, late = 0;
    (void)unused;
    born(&elder, NULL, 0);
    for (uintptr_t i = 0; i < 3; i++) pthread_create(&t[i], NULL, cpu, (void *)i);
    for (unsigned n = 1; n <= ROUNDS; n++) {
        parent = born(NULL, &elder, 0);
        child[0] = born(NULL, parent, 0);
        child[1] = born(NULL, parent, 1);
        __atomic_store_n(&done, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&ready, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&round_no, n, __ATOMIC_RELEASE);
        unsigned w = 0;
        while (__atomic_load_n(&done, __ATOMIC_ACQUIRE) != 3) rest(&w);
        left = GetETask(&elder.pr_Task);
        assert(!left->et_Children.lh_Head->ln_Succ && "no child left behind");
        struct Node *ended = REMHEAD(&left->et_TaskMsgPort.mp_MsgList);
        assert((!ended || !REMHEAD(&left->et_TaskMsgPort.mp_MsgList)) && "told once");
        if (ended) { free(ended); late++; } else early++;
    }
    __atomic_store_n(&round_no, ~0U, __ATOMIC_RELEASE);
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    assert(signals == ROUNDS);
    assert(early && late && "both orders seen");
    printf("PASS %u rounds, child told its parent %u times, the grandparent %u\n", ROUNDS, early, late);
    return 0;
}
'''.replace('static pthread_barrier_t_ *unused;\n', '').replace('    (void)unused;\n', '')

intern = (ROOT / 'rom/exec/exec_intern.h').read_text(encoding='latin-1')
start = intern.index('#define TASK_FAMILY_LOCK() do')
lock = intern[start:intern.index('#else', start)]
util = (ROOT / 'rom/exec/exec_util.c').read_text(encoding='latin-1')
start = util.index('Exec_CleanupETask(struct Task *task')
cleanup = util[start:util.index('\n}', start) + 2]
under = '    parent = et->et_Parent ? GetETask(et->et_Parent) : NULL;\n'
taken = '    TASK_FAMILY_LOCK();\n'
assert cleanup.count(under) == 1 and cleanup.count(taken) == 1
cases = {'production': (cleanup, [], 20000), 'no-lock': (cleanup, ['-DNO_LOCK'], 20000),
         'parent-found-before-the-lock': (cleanup.replace(under, '').replace(taken, under + taken), [], 200000)}
with tempfile.TemporaryDirectory(prefix='task-family-') as tmp:
    for name, (body, flags, rounds) in cases.items():
        f = Path(tmp) / (name + '.c')
        f.write_text(HOST.replace('@LOCK@', lock).replace('@CLEANUP@', body))
        subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-fno-strict-aliasing', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-DROUNDS={rounds}U', *flags, str(f), '-o', str(f.with_suffix(''))], check=True)
        try:
            r = subprocess.run([str(f.with_suffix(''))], capture_output=True, text=True, timeout=20)
            code, err = r.returncode, r.stderr
        except subprocess.TimeoutExpired:
            code, err, r = 1, 'hung', None
        if name == 'production':
            assert code == 0, err
            print(r.stdout.strip())
        else:
            assert code != 0, name + ' was not noticed'
            print('REJECTED', name)
