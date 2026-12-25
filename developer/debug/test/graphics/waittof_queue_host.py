#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Run the WaitTOF() queue and the DBufInfo replies of graphics.library on the host.

The code under test is taken from the sources as it stands: WaitTOF(), the
VBlank server TOF_VBlank(), the task removal hook, the DBufInfo functions and
the helpers of graphics_intern.h. Exec is a model: a task is a thread, a
signal a flag under a mutex, tof_lock a mutex. It is built twice, with
__AROSEXEC_SMP__ (every thread is a CPU of its own, Disable() masks nothing
for the others) and without (Disable() is the one CPU's interrupt mask, which
the VBlank server needs for as long as it runs).

Each build runs fixed interleavings, then random ones under
ThreadSanitizer. The model stops at the first of these:
 - WaitTOF() returns with no signal, or a queued task is not woken by the
   VBlank it queued for or the next (a lost wake-up ends in the watchdog);
 - the queue is touched without its protection, a task is woken or a message
   replied with tof_lock held;
 - a DBufInfo is touched after the reply that gives it back to its owner, is
   replied twice, or is not replied at the VBlank it is due;
and, in the build with __AROSEXEC_SMP__ only:
 - the server signals a task that is not in WaitTOF(), twice, or removed;
 - its SIGF_SINGLE is still set when WaitTOF() returns;
 - a task that queues while the server runs is woken by that VBlank;
 - a record that is not on the queue is taken off it, or the record of a
   removed task is still queued;
 - WaitTOF() takes tof_lock more often than its three fixed times.
A task that finds no memory for a wait record has it in its stack. That
stack frame is overwritten after WaitTOF() returns, and a removed task's
thread is ended inside Wait() and joined, so a late look at such a record is
a data race or a fault; one random run has every record there. The build
without __AROSEXEC_SMP__ has the node in the stack always, and no task is
removed inside WaitTOF() there: that code does not handle it.

Source mutations that take one guarantee away each have to stop at the
check that names it; a model that lets them pass proves nothing.

This is a model of the protocol, not of exec or of the hardware: Signal()
across CPUs, the spinlock, interrupt masking and task removal are the real
ones only on the target.

It needs a host C compiler with ThreadSanitizer and no build tree:

    python3 developer/debug/test/graphics/waittof_queue_host.py [--cc CC] [--keep DIRECTORY]
"""
from pathlib import Path
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
GRAPHICS = ROOT / "rom/graphics"


def cut(text, start, end=None):
    first = text.index(start)
    return text[first:text.index(end, first)] if end else text[first:]


def sources():
    intern = (GRAPHICS / "graphics_intern.h").read_text(encoding="latin-1")
    init = (GRAPHICS / "graphics_init.c").read_text(encoding="latin-1")
    waittof = (GRAPHICS / "waittof.c").read_text(encoding="latin-1")
    change = (GRAPHICS / "changevpbitmap.c").read_text(encoding="latin-1")

    # What is not run here is at least read: the hook is added once the
    # queue exists and before the server, and the immediate path of
    # ChangeVPBitMap() replies through the same function as the server.
    opened = cut(init, "static int GfxOpen(", "ADD2INITLIB")
    assert (opened.index("NEWLIST(&LIBBASE->TOF_WaitQ)")
            < opened.index("AddTaskNotifyHook(")
            < opened.index("AddIntServer(INTB_VERTB"))
    assert "(HOOKFUNC)TOF_TaskRemoved" in opened
    immediate = cut(change, "    if (displayed)", "AROS_LIBFUNC_EXIT")
    assert "internal_ReplyDBufInfo(db, GfxBase);" in immediate
    assert "ReplyMsg(" not in immediate

    return {
        "helpers": cut(intern, "static inline void gfx_LockTOF",
                       "/* FIXME: Remove these #define xxxBase hacks"),
        "tasks": cut(init, "void internal_ReplyDBufInfo(", "static int GfxInit("),
        "server": cut(init, "#define TOF_WAKE_BATCH"),
        "waittof": cut(waittof, "    AROS_LIBFUNC_INIT", "    AROS_LIBFUNC_EXIT"),
    }


# name, part, (text, replacement) pairs, builds, check it has to stop at
MUTATIONS = (
    ("a record that is taken off the queue is not marked", "helpers",
     (("    rec->tw_Uses++;\n", ""),),
     ("SMP",), "a record that is not on TOF_WaitQ is taken off it"),
    ("the removal hook leaves the record queued", "tasks",
     (("if (rec->tw_Task == task)", "if (0)"),),
     ("SMP",), "the record of a removed task is still on TOF_WaitQ"),
    ("the message with a reply port is replied first", "tasks",
     (("if (first->mn_ReplyPort && !last->mn_ReplyPort)", "if (0)"),),
     ("SMP", "UP"), "ReplyMsg() into a DBufInfo that its owner has freed"),
    ("WaitTOF() does not wait for the server's signal", "waittof",
     (("        gfx_SettleTOF(GfxBase, taken);\n", "        (void)taken;\n"),),
     ("SMP",), "the VBlank server signals a task that is not in WaitTOF()"),
    ("the server does not count the tasks it holds", "server",
     (("        PrivGBase(GfxBase)->tof_taken += count;\n", ""),),
     ("SMP",), "the VBlank server signals a task that is not in WaitTOF()"),
    ("WaitTOF() leaves the server's late signal set", "waittof",
     (("        gfx_SettleTOF(GfxBase, taken);\n        SetSignal(0, SIGF_SINGLE);\n",
       "        gfx_SettleTOF(GfxBase, taken);\n"),),
     ("SMP",), "SIGF_SINGLE of the VBlank server is still set after WaitTOF()"),
    ("the removal hook does not wait for the server's signal", "tasks",
     (("    gfx_SettleTOF(GfxBase, taken);\n", "    (void)taken;\n"),),
     ("SMP",), "Signal() of a removed task"),
    ("the server takes the tasks that queued during its VBlank", "server",
     ((" || (rec->tw_Frame == GfxBase->VBCounter)", ""),),
     ("SMP",), "a task that queues while the server runs waits for the next VBlank"),
    ("a DBufInfo that is still queued is queued a second time", "server",
     (("        if (*link == db)\n", "        if (0)\n"),),
     ("SMP", "UP"), "every queued DBufInfo is replied once at its VBlank"),
    ("the server stops after its first list of DBufInfos", "server",
     (("        if (count < TOF_REPLY_BATCH)\n            break;\n", "        break;\n"),),
     ("SMP", "UP"), "every queued DBufInfo is replied once at its VBlank"),
)

# One that no check of the model sees: only the overwritten stack frame of
# the task that returned tells, as a data race.
LATE_LOOK = (
    "the server looks at a record after its task was free to return", "server",
    (("            gfx_TakeTOFWait(GfxBase, rec);\n",
      "            gfx_TakeTOFWait(GfxBase, rec);\n            tls.last_taken = (struct Node *)rec;\n"),
     ("        __atomic_fetch_add(&PrivGBase(GfxBase)->tof_signalled, count, __ATOMIC_RELEASE);\n",
      "        __atomic_fetch_add(&PrivGBase(GfxBase)->tof_signalled, count, __ATOMIC_RELEASE);\n"
      "        if (tls.last_taken) LOOK_AT(tls.last_taken);\n")),
)

PREFIX = r'''
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int16_t BOOL;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef void *APTR;
typedef void (*HOOKFUNC)(void);
#define TRUE 1
#define FALSE 0
#define SIGF_SINGLE (1U << 4)
#define NT_FREEMSG 6
#define NT_REPLYMSG 7
#define TNA_REMOVED 2
#define SPINLOCK_MODE_WRITE 1
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 0x10000

static void fail(const char *what)
{
    fprintf(stderr, "CHECK FAILED: %s\n", what);
    fflush(stderr);
    _exit(3);
}
#define CHECK(condition, what) do { if (!(condition)) fail(what); } while (0)

/* A read that the compiler keeps */
#define LOOK_AT(node) ((void)*(struct Node *volatile *)&(node)->ln_Succ)

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct MinNode { struct MinNode *mln_Succ, *mln_Pred; };
struct MinList { struct MinNode *mlh_Head, *mlh_Tail, *mlh_TailPred; };
struct MsgPort { pthread_mutex_t m; pthread_cond_t cv; int replies, expect; };
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct DBufInfo
{
    APTR dbi_Link1; ULONG dbi_Count1; struct Message dbi_SafeMessage; APTR dbi_UserData1;
    APTR dbi_Link2; ULONG dbi_Count2; struct Message dbi_DispMessage; APTR dbi_UserData2;
};
struct Hook { struct { APTR succ, pred; } h_MinNode; HOOKFUNC h_Entry, h_SubEntry; APTR h_Data; };
struct ExecBase { int unused; };
struct ExecLockBase { int unused; };
typedef struct { pthread_mutex_t m; } spinlock_t;
struct GfxBase { struct List TOF_WaitQ; ULONG VBCounter; struct ExecBase *ExecBase; };
struct GfxBase_intern
{
    struct GfxBase gfxbase;
    struct DBufInfo *dbuf_pending;
#if defined(__AROSEXEC_SMP__)
    struct ExecLockBase *tof_ExecLockBase;
    spinlock_t tof_lock;
    struct MinList tof_free;
    ULONG tof_taken;
    ULONG tof_signalled;
    struct Hook tof_taskhook;
#endif
};
#define PrivGBase(x) ((struct GfxBase_intern *)x)

/* A task of the model. Everything below the condition is under m. */
struct Task
{
    pthread_t thread;
    pthread_mutex_t m;
    pthread_cond_t cv;
    ULONG sigrecvd;
    int vb_pending;     /* the SIGF_SINGLE that is set came, or also came, from the VBlank server */
    int vb_signals;     /* signals of the server during this WaitTOF() */
    unsigned woke_inv;  /* the VBlank that sent it, counted from 1 */
    int foreign;        /* somebody else sent SIGF_SINGLE during this WaitTOF() */
    int in_waittof;
    int blocked;        /* asleep in Wait() */
    int hold_wait, at_wait;     /* fixed interleavings: stop at the door of Wait() */
    int kill_req, parked, removed;
    /* under the queue's protection */
    struct Node *node;
    unsigned queued_done;       /* VBlanks over when the node was queued */
    /* under gm */
    int enables, returned;
    /* the thread's own */
    int in_stack;       /* this WaitTOF() found no memory: its record is in the stack */
    unsigned long calls, by_server, by_other, both, covered, settled, stack_calls;
};
struct TaskNotifyMsg { ULONG tnm_Action; struct Task *tnm_Task; };

static __thread struct
{
    struct Task *task;
    int idnest;         /* Disable() depth: the interrupts of this thread's CPU are off */
    int in_interrupt;   /* this thread is the VBlank server */
    int tof_held;
    int taken;          /* nodes the server took off the queue since it last released tof_lock */
    int locks;          /* times this thread took tof_lock */
    struct Node *last_taken;    /* for the mutation that looks at a node too late */
    int *enables;       /* counts Enable() calls, under gm */
    unsigned rng;
} tls;

static struct ExecBase model_execbase;
static struct ExecBase *SysBase = &model_execbase;
#if defined(__AROSEXEC_SMP__)
static struct ExecLockBase model_execlockbase;
#endif
static struct GfxBase_intern gfx;
#define GFX (&gfx.gfxbase)
static atomic_uint vb_started, vb_done;
static atomic_ulong records;    /* wait records allocated */
static int stress;
static int no_memory;   /* AllocMem(): 0 succeeds, 1 fails, 2 fails now and then */
static pthread_mutex_t gm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gc = PTHREAD_COND_INITIALIZER;
#if !defined(__AROSEXEC_SMP__)
/* The interrupt mask of the one CPU: whoever has interrupts off holds it. */
static pthread_mutex_t cpu = PTHREAD_MUTEX_INITIALIZER;
#endif

static unsigned rnd(void)
{
    unsigned x = tls.rng;

    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return tls.rng = x;
}

static void model_Disable(struct ExecBase *sysbase)
{
    CHECK(sysbase == &model_execbase, "Disable() with a wrong SysBase");
#if !defined(__AROSEXEC_SMP__)
    if (!tls.in_interrupt && tls.idnest == 0)
        pthread_mutex_lock(&cpu);
#endif
    tls.idnest++;
}

static void model_Enable(struct ExecBase *sysbase)
{
    CHECK(sysbase == &model_execbase, "Enable() with a wrong SysBase");
    CHECK(tls.idnest > 0, "Enable() without Disable()");
    CHECK(!tls.tof_held, "Enable() with tof_lock held");
    tls.idnest--;
#if !defined(__AROSEXEC_SMP__)
    if (!tls.in_interrupt && tls.idnest == 0)
        pthread_mutex_unlock(&cpu);
#endif
    if (tls.enables)
    {
        pthread_mutex_lock(&gm);
        (*tls.enables)++;
        pthread_cond_broadcast(&gc);
        pthread_mutex_unlock(&gm);
    }
}
#define Disable() model_Disable(SysBase)
#define Enable() model_Enable(SysBase)

static void queue_access(void)
{
#if defined(__AROSEXEC_SMP__)
    CHECK(tls.tof_held, "TOF_WaitQ touched without tof_lock");
#else
    CHECK(tls.in_interrupt || tls.idnest > 0, "TOF_WaitQ touched with interrupts on");
#endif
}

#define NEWLIST(l) do { (l)->lh_Head = (struct Node *)&(l)->lh_Tail; (l)->lh_Tail = NULL; \
                        (l)->lh_TailPred = (struct Node *)&(l)->lh_Head; } while (0)
#define ForeachNode(list, node) \
    for (node = (void *)((struct List *)(list))->lh_Head; ((struct Node *)(node))->ln_Succ; \
         node = (void *)((struct Node *)(node))->ln_Succ)
#define ForeachNodeSafe(list, current, next) \
    for (current = (void *)((struct List *)(list))->lh_Head; \
         (next = (void *)((struct Node *)(current))->ln_Succ); current = (void *)next)
#define IsListEmpty(l) (((struct List *)(l))->lh_TailPred == (struct Node *)(l))

static void AddTail(struct List *list, struct Node *node)
{
    queue_access();
    tls.task->node = node;
    tls.task->queued_done = atomic_load(&vb_done);
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    node->ln_Pred = list->lh_TailPred;
    list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}

#if !defined(__AROSEXEC_SMP__)
static void Remove(struct Node *node)
{
    queue_access();
    CHECK(node->ln_Succ && node->ln_Pred && node->ln_Pred->ln_Succ == node &&
          node->ln_Succ->ln_Pred == node, "Remove() of a node that is on no list");
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
}
#endif

#if defined(__AROSEXEC_SMP__)
/* The list macros of exec/lists.h, as the sources use them on the wait records */
static struct Node *model_take(struct Node *node)
{
    struct Node *queued;

    queue_access();
    for (queued = gfx.gfxbase.TOF_WaitQ.lh_Head; queued->ln_Succ; queued = queued->ln_Succ)
        if (queued == node)
            break;
    CHECK(queued == node, "a record that is not on TOF_WaitQ is taken off it");
    if (tls.in_interrupt)
        tls.taken++;
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
    return node;
}

static void model_addhead(struct List *list, struct Node *node)
{
    queue_access();
    node->ln_Succ = list->lh_Head;
    node->ln_Pred = (struct Node *)&list->lh_Head;
    list->lh_Head->ln_Pred = node;
    list->lh_Head = node;
}

static struct Node *model_remhead(struct List *list)
{
    struct Node *node = list->lh_Head;

    queue_access();
    if (!node->ln_Succ)
        return NULL;
    list->lh_Head = node->ln_Succ;
    node->ln_Succ->ln_Pred = (struct Node *)&list->lh_Head;
    return node;
}
#define REMOVE(n) model_take((struct Node *)(n))
#define ADDHEAD(l, n) model_addhead((struct List *)(l), (struct Node *)(n))
#define ADDTAIL(l, n) AddTail((struct List *)(l), (struct Node *)(n))
#define REMHEAD(l) model_remhead((struct List *)(l))

static void *model_AllocMem(size_t size, ULONG flags)
{
    CHECK(flags == (MEMF_PUBLIC | MEMF_CLEAR), "AllocMem() flags");
    CHECK(!tls.tof_held && tls.idnest == 0, "AllocMem() with tof_lock held or interrupts off");
    if (no_memory == 1 || (no_memory == 2 && (rnd() & 3) == 0))
    {
        tls.task->in_stack = 1;
        return NULL;
    }
    atomic_fetch_add(&records, 1);
    return calloc(1, size);
}
#define AllocMem(size, flags) model_AllocMem(size, flags)
#endif

#if defined(__AROSEXEC_SMP__)
/* What happens between the server's release of tof_lock and its Signal() calls */
static void server_window(void);

static void model_ObtainLock(struct ExecLockBase *base, spinlock_t *lock, int mode, int flags)
{
    CHECK(base == &model_execlockbase && mode == SPINLOCK_MODE_WRITE && flags == 0, "ObtainLock() arguments");
    CHECK(tls.in_interrupt || tls.idnest > 0, "tof_lock taken with interrupts on");
    CHECK(!tls.tof_held, "tof_lock taken twice");
    pthread_mutex_lock(&lock->m);
    tls.tof_held = 1;
    tls.locks++;
}

static void model_ReleaseLock(struct ExecLockBase *base, spinlock_t *lock, int flags)
{
    int holds_tasks = tls.in_interrupt && tls.taken;

    CHECK(base == &model_execlockbase && flags == 0, "ReleaseLock() arguments");
    CHECK(tls.tof_held, "tof_lock released by another");
    tls.tof_held = 0;
    tls.taken = 0;
    pthread_mutex_unlock(&lock->m);
    if (holds_tasks)
        server_window();
}
#define ObtainLock(lock, mode, flags) model_ObtainLock(ExecLockBase, lock, mode, flags)
#define ReleaseLock(lock, flags) model_ReleaseLock(ExecLockBase, lock, flags)
#endif

static struct Task *FindTask(const char *name)
{
    CHECK(name == NULL, "FindTask() by name");
    return tls.task;
}

static void Signal(struct Task *task, ULONG signals)
{
    CHECK(!tls.tof_held, "Signal() with tof_lock held");
    pthread_mutex_lock(&task->m);
    CHECK(!task->removed, "Signal() of a removed task");
    if (tls.in_interrupt)
    {
        CHECK(task->in_waittof, "the VBlank server signals a task that is not in WaitTOF()");
#if defined(__AROSEXEC_SMP__)
        CHECK(task->vb_signals == 0, "the VBlank server signals a task twice in one WaitTOF()");
#endif
        /* With one CPU a second VBlank may come before the task has run */
        if (!task->vb_signals)
            task->woke_inv = atomic_load(&vb_started);
        task->vb_signals++;
        task->vb_pending = 1;
    }
    else if (signals & SIGF_SINGLE)
        task->foreign = 1;
    task->sigrecvd |= signals;
    pthread_cond_broadcast(&task->cv);
    pthread_mutex_unlock(&task->m);
}

static ULONG SetSignal(ULONG newsignals, ULONG mask)
{
    struct Task *me = tls.task;
    ULONG old;

    pthread_mutex_lock(&me->m);
    old = me->sigrecvd;
    me->sigrecvd = (old & ~mask) | (newsignals & mask);
    if (!(me->sigrecvd & SIGF_SINGLE))
        me->vb_pending = 0;
    pthread_mutex_unlock(&me->m);
    return old;
}

/*
 * Wait() lets the interrupts of the CPU in while the task sleeps and returns
 * with them as they were. A task that is being removed never returns.
 */
static ULONG Wait(ULONG signals)
{
    struct Task *me = tls.task;
    ULONG got;
#if !defined(__AROSEXEC_SMP__)
    int masked = tls.idnest > 0;
#endif

    CHECK(!tls.tof_held, "Wait() with tof_lock held");
    pthread_mutex_lock(&me->m);
    while (me->hold_wait)
    {
#if !defined(__AROSEXEC_SMP__)
        CHECK(0, "with one CPU nothing runs between the queueing and Wait()");
#endif
        me->at_wait = 1;
        pthread_cond_broadcast(&me->cv);
        pthread_cond_wait(&me->cv, &me->m);
    }
    for (;;)
    {
        if (me->kill_req)
        {
#if !defined(__AROSEXEC_SMP__)
            if (masked)
                pthread_mutex_unlock(&cpu);
#endif
            me->parked = 1;
            pthread_cond_broadcast(&me->cv);
            while (!me->removed)
                pthread_cond_wait(&me->cv, &me->m);
            pthread_mutex_unlock(&me->m);
            pthread_exit(NULL);
        }
        if (me->sigrecvd & signals)
            break;
#if !defined(__AROSEXEC_SMP__)
        if (masked)
            pthread_mutex_unlock(&cpu);
#endif
        me->blocked = 1;
        pthread_cond_broadcast(&me->cv);
        pthread_cond_wait(&me->cv, &me->m);
        me->blocked = 0;
#if !defined(__AROSEXEC_SMP__)
        if (masked)
        {
            pthread_mutex_unlock(&me->m);
            pthread_mutex_lock(&cpu);
            pthread_mutex_lock(&me->m);
        }
#endif
    }
    got = me->sigrecvd & signals;
    me->sigrecvd &= ~signals;
    if (got & SIGF_SINGLE)
        me->vb_pending = 0;
    pthread_mutex_unlock(&me->m);
    tls.enables = &me->enables;
    return got;
}

#define NDBUF 12
static struct DBufInfo dbufs[NDBUF];
static struct MsgPort ports[NDBUF];
static int dbuf_live[NDBUF];
static pthread_mutex_t dbm = PTHREAD_MUTEX_INITIALIZER;
static int free_at_reply;   /* the owner frees the structure the moment its last reply is on the port */

static void ReplyMsg(struct Message *message)
{
    struct MsgPort *port;
    int slot = (int)(((char *)message - (char *)dbufs) / (long)sizeof(struct DBufInfo));

    CHECK(!tls.tof_held, "ReplyMsg() with tof_lock held");
    pthread_mutex_lock(&dbm);
    CHECK(dbuf_live[slot], "ReplyMsg() into a DBufInfo that its owner has freed");
    pthread_mutex_unlock(&dbm);

    port = message->mn_ReplyPort;
    if (!port)
    {
        message->mn_Node.ln_Type = NT_FREEMSG;
        return;
    }
    pthread_mutex_lock(&port->m);
    message->mn_Node.ln_Type = NT_REPLYMSG;
    port->replies++;
    if (free_at_reply && port->replies == port->expect)
    {
        pthread_mutex_lock(&dbm);
        dbuf_live[slot] = 0;
        pthread_mutex_unlock(&dbm);
    }
    pthread_cond_broadcast(&port->cv);
    pthread_mutex_unlock(&port->m);
}

#define AROS_UFH3S(type, name, a1, a2, a3) static type name(a1, a2, a3)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
#define AROS_LIBFUNC_INIT
#define AROS_INTH1(name, type, data) static ULONG name(type data, struct ExecBase *SysBase) {
#define AROS_INTFUNC_INIT
#define AROS_INTFUNC_EXIT }

void internal_QueueDBufInfo(struct DBufInfo *db, struct GfxBase *GfxBase);
void internal_ReplyDBufInfo(struct DBufInfo *db, struct GfxBase *GfxBase);
'''

HARNESS = r'''
/* ------------------------------------------------------------------ */

static void queue_lock(void)
{
    model_Disable(&model_execbase);
#if defined(__AROSEXEC_SMP__)
    model_ObtainLock(&model_execlockbase, &gfx.tof_lock, SPINLOCK_MODE_WRITE, 0);
#endif
}

static void queue_unlock(void)
{
    int *counted = tls.enables;

#if defined(__AROSEXEC_SMP__)
    model_ReleaseLock(&model_execlockbase, &gfx.tof_lock, 0);
#endif
    tls.enables = NULL;
    model_Enable(&model_execbase);
    tls.enables = counted;
}

static void check_not_queued(struct Task *task)
{
#if defined(__AROSEXEC_SMP__)
    struct TOFWait *rec;

    queue_lock();
    ForeachNode(&GFX->TOF_WaitQ, rec)
        CHECK(rec->tw_Task != task, "the record of a removed task is still on TOF_WaitQ");
    queue_unlock();
#else
    struct Node *node;

    queue_lock();
    ForeachNode(&GFX->TOF_WaitQ, node)
        CHECK(node->ln_Name != (char *)task, "the node of a removed task is still on TOF_WaitQ");
    queue_unlock();
#endif
}

static int queue_length(void)
{
    struct Node *node;
    int length = 0;

    queue_lock();
    ForeachNode(&GFX->TOF_WaitQ, node)
        length++;
    queue_unlock();
    return length;
}

/* One VBlank interrupt: masked for as long as it runs, on its own CPU. */
static void run_vblank(void)
{
#if !defined(__AROSEXEC_SMP__)
    pthread_mutex_lock(&cpu);
#endif
    tls.in_interrupt = 1;
    atomic_fetch_add(&vb_started, 1);
    TOF_VBlank(GFX, &model_execbase);
    CHECK(!tls.tof_held, "the VBlank server returns with tof_lock");
    atomic_fetch_add(&vb_done, 1);
    tls.in_interrupt = 0;
#if !defined(__AROSEXEC_SMP__)
    pthread_mutex_unlock(&cpu);
#endif
}

/* task.resource's RemTask(): the hooks, then the task is gone. */
static void model_RemTask(struct Task *task)
{
#if defined(__AROSEXEC_SMP__)
    struct TaskNotifyMsg msg = { TNA_REMOVED, task };

    ((void (*)(struct Hook *, struct Task *, struct TaskNotifyMsg *))gfx.tof_taskhook.h_Entry)
        (&gfx.tof_taskhook, task, &msg);
    CHECK(tls.idnest == 0 && !tls.tof_held, "the removal hook returns as it was called");
#endif
    check_not_queued(task);
    pthread_mutex_lock(&task->m);
    task->removed = 1;
    pthread_cond_broadcast(&task->cv);
    pthread_mutex_unlock(&task->m);
}

/* The task sleeps for good, as one that another task is about to remove. */
static void park(struct Task *task)
{
    pthread_mutex_lock(&task->m);
    task->kill_req = 1;
    pthread_cond_broadcast(&task->cv);
    while (!task->parked)
        pthread_cond_wait(&task->cv, &task->m);
    pthread_mutex_unlock(&task->m);
}

static void task_init(struct Task *task)
{
    memset(task, 0, sizeof(*task));
    pthread_mutex_init(&task->m, NULL);
    pthread_cond_init(&task->cv, NULL);
}

static void task_enter(struct Task *me)
{
    tls.task = me;
    tls.rng = (unsigned)(uintptr_t)me * 2654435761u + 1;
}

static __attribute__((noinline)) void call_WaitTOF(void)
{
    WaitTOF(GFX);
}

/* Gives the stack that WaitTOF() used another use; tells whether its node was in it. */
static __attribute__((noinline)) int scribble(struct Task *me)
{
    volatile unsigned char frame[4096];
    uintptr_t node = (uintptr_t)me->node, low = (uintptr_t)frame;
    unsigned i;

    for (i = 0; i < sizeof(frame); i++)
        frame[i] = 0xA5;
    return node >= low && node + sizeof(struct Node) <= low + sizeof(frame);
}

static void one_waittof(struct Task *me)
{
    pthread_mutex_lock(&gm);
    me->enables = 0;
    me->returned = 0;
    pthread_mutex_unlock(&gm);
    pthread_mutex_lock(&me->m);
    me->in_waittof = 1;
    me->vb_signals = 0;
    me->woke_inv = 0;
    me->foreign = 0;
    pthread_mutex_unlock(&me->m);

    tls.locks = 0;
    me->in_stack = 0;
    call_WaitTOF();
    tls.enables = NULL;
#if defined(__AROSEXEC_SMP__)
    CHECK(tls.locks <= 3, "WaitTOF() takes tof_lock to queue, to leave, and once more for a new record");
    CHECK(scribble(me) == me->in_stack, "the record is in the stack only when there is no memory");
    me->stack_calls += me->in_stack;
    me->covered += me->in_stack;
#else
    me->stack_calls++;
    me->covered += scribble(me);
#endif

    CHECK(tls.idnest == 0 && !tls.tof_held, "WaitTOF() returns as it was called");
    pthread_mutex_lock(&me->m);
    CHECK(!me->vb_pending, "SIGF_SINGLE of the VBlank server is still set after WaitTOF()");
    CHECK(me->woke_inv || me->foreign, "WaitTOF() returned and nothing had signalled the task");
    if (me->woke_inv)
        CHECK(me->woke_inv >= me->queued_done + 1 && me->woke_inv <= me->queued_done + 2,
              "a queued task is woken by the VBlank it queued for, or the next");
    me->calls++;
    if (me->woke_inv && me->foreign) me->both++;
    else if (me->woke_inv) me->by_server++;
    else me->by_other++;
    me->in_waittof = 0;
    pthread_mutex_unlock(&me->m);

    pthread_mutex_lock(&gm);
    if (me->enables > 1)
        me->settled++;      /* Enable() more than once after Wait(): it waited for the server */
    me->returned = 1;
    pthread_cond_broadcast(&gc);
    pthread_mutex_unlock(&gm);
}

static void wait_blocked(struct Task *task)
{
    pthread_mutex_lock(&task->m);
    while (!task->blocked)
        pthread_cond_wait(&task->cv, &task->m);
    pthread_mutex_unlock(&task->m);
}

static void *once_main(void *arg)
{
    task_enter(arg);
    one_waittof(arg);
    return NULL;
}

static void *forever_main(void *arg)
{
    task_enter(arg);
    for (;;)
        one_waittof(arg);
    return NULL;
}

/* ---------------- fixed interleavings ---------------- */

#if defined(__AROSEXEC_SMP__)
#define WINDOW_OTHER_SIGNAL 1
#define WINDOW_REMOVAL 2
#define WINDOW_QUEUE 3
static struct { int armed; struct Task *task; int go, hook_enables, removed; } window;

static void server_window(void)
{
    struct Task *task = window.task;

    if (stress)
    {
        unsigned r = rnd();

        if ((r & 3) == 0) usleep((r >> 8) % 150);
        else if (r & 4) sched_yield();
        return;
    }
    if (!window.armed)
        return;

    if (window.armed == WINDOW_OTHER_SIGNAL)
    {
        /* Something else wakes the task before the server's signal */
        tls.in_interrupt = 0;
        Signal(task, SIGF_SINGLE);
        tls.in_interrupt = 1;
        pthread_mutex_lock(&gm);
        while (!task->returned && task->enables < 2)
            pthread_cond_wait(&gc, &gm);
        pthread_mutex_unlock(&gm);
    }
    else if (window.armed == WINDOW_QUEUE)
    {
        /* A task queues itself while the server is at work */
        pthread_create(&task->thread, NULL, once_main, task);
        wait_blocked(task);
    }
    else
    {
        /* Another task removes it before the server's signal */
        pthread_mutex_lock(&gm);
        window.go = 1;
        pthread_cond_broadcast(&gc);
        while (!window.removed && window.hook_enables < 2)
            pthread_cond_wait(&gc, &gm);
        pthread_mutex_unlock(&gm);
    }
    window.armed = 0;
}

static void *remover_main(void *arg)
{
    struct Task *victim = arg;
    static struct Task self;

    task_init(&self);
    task_enter(&self);
    pthread_mutex_lock(&gm);
    while (!window.go)
        pthread_cond_wait(&gc, &gm);
    pthread_mutex_unlock(&gm);

    park(victim);
    tls.enables = &window.hook_enables;
    model_RemTask(victim);
    tls.enables = NULL;
    pthread_mutex_lock(&gm);
    window.removed = 1;
    pthread_cond_broadcast(&gc);
    pthread_mutex_unlock(&gm);
    return NULL;
}
#endif

static void dbuf_setup(int slot, int safe_port, int disp_port)
{
    struct DBufInfo *db = &dbufs[slot];

    memset(db, 0, sizeof(*db));
    ports[slot].replies = 0;
    ports[slot].expect = safe_port + disp_port;
    db->dbi_SafeMessage.mn_ReplyPort = safe_port ? &ports[slot] : NULL;
    db->dbi_DispMessage.mn_ReplyPort = disp_port ? &ports[slot] : NULL;
    pthread_mutex_lock(&dbm);
    dbuf_live[slot] = 1;
    pthread_mutex_unlock(&dbm);
}

static void directed(void)
{
    static struct Task tasks[32], self;
#if defined(__AROSEXEC_SMP__)
    pthread_t remover;
    struct MinList unused;
#endif
    int i, ports_of;

    task_init(&self);
    task_enter(&self);

    /* More waiters than one pass of the server takes: one VBlank wakes all */
    for (i = 0; i < 20; i++)
    {
        task_init(&tasks[i]);
        pthread_create(&tasks[i].thread, NULL, once_main, &tasks[i]);
        wait_blocked(&tasks[i]);
    }
    CHECK(queue_length() == 20, "twenty tasks queued");
    run_vblank();
    for (i = 0; i < 20; i++)
    {
        pthread_join(tasks[i].thread, NULL);
        CHECK(tasks[i].by_server == 1, "woken by the VBlank");
#if !defined(__AROSEXEC_SMP__)
        CHECK(tasks[i].covered == 1, "its frame was overwritten");
#endif
    }
    CHECK(queue_length() == 0, "the queue is empty after the VBlank");
#if defined(__AROSEXEC_SMP__)
    CHECK(atomic_load(&records) == 20, "a record for each task");
#endif
    run_vblank();

    /* Woken by something else: the task takes its own node off, no VBlank signals it */
    task_init(&tasks[20]);
    pthread_create(&tasks[20].thread, NULL, once_main, &tasks[20]);
    wait_blocked(&tasks[20]);
    Signal(&tasks[20], SIGF_SINGLE);
    pthread_join(tasks[20].thread, NULL);
    CHECK(tasks[20].by_other == 1 && queue_length() == 0, "woken by another signal, node off the queue");
    run_vblank();

    /* Both replies of a DBufInfo, the owner freeing it at its last one */
    free_at_reply = 1;
    for (ports_of = 0; ports_of < 8; ports_of++)
    {
        struct DBufInfo *db = &dbufs[0];

        dbuf_setup(0, ports_of & 1, (ports_of >> 1) & 1);
        if (ports_of & 4)
            internal_ReplyDBufInfo(db, GFX);        /* ChangeVPBitMap() of a ViewPort that is not shown */
        else
        {
            internal_QueueDBufInfo(db, GFX);
            CHECK(gfx.dbuf_pending == db && ports[0].replies == 0, "queued until the VBlank");
            run_vblank();
            CHECK(gfx.dbuf_pending == NULL, "replied at the VBlank it waited for");
        }
        CHECK(ports[0].replies == ports[0].expect, "every message with a port is replied");
        CHECK(db->dbi_SafeMessage.mn_Node.ln_Type == ((ports_of & 1) ? NT_REPLYMSG : NT_FREEMSG) &&
              db->dbi_DispMessage.mn_Node.ln_Type == ((ports_of & 2) ? NT_REPLYMSG : NT_FREEMSG),
              "both messages are replied");
    }
    free_at_reply = 0;

    /* More DBufInfos due at one VBlank than the server takes in one pass */
    for (i = 0; i < NDBUF - 1; i++)
    {
        dbuf_setup(i, 1, 0);
        internal_QueueDBufInfo(&dbufs[i], GFX);
    }
    run_vblank();
    for (i = 0; i < NDBUF - 1; i++)
        CHECK(ports[i].replies == 1 && dbufs[i].dbi_Link1 == NULL && dbufs[i].dbi_Count1 == 0,
              "every queued DBufInfo is replied once at its VBlank");
    CHECK(gfx.dbuf_pending == NULL, "none is left queued");

    /* One that is still queued is queued again, with others before and after it */
    for (i = 0; i < 3; i++)
        dbuf_setup(i, 1, 0);
    internal_QueueDBufInfo(&dbufs[0], GFX);
    internal_QueueDBufInfo(&dbufs[1], GFX);
    internal_QueueDBufInfo(&dbufs[2], GFX);
    internal_QueueDBufInfo(&dbufs[1], GFX);
    run_vblank();
    for (i = 0; i < 3; i++)
        CHECK(ports[i].replies == 1, "every queued DBufInfo is replied once at its VBlank");
    CHECK(gfx.dbuf_pending == NULL, "none is left queued");
    run_vblank();
    for (i = 0; i < 3; i++)
        CHECK(ports[i].replies == 1, "every queued DBufInfo is replied once at its VBlank");

#if defined(__AROSEXEC_SMP__)
    /* Removed by another task while it sleeps in WaitTOF() */
    task_init(&tasks[21]);
    pthread_create(&tasks[21].thread, NULL, once_main, &tasks[21]);
    wait_blocked(&tasks[21]);
    park(&tasks[21]);
    model_RemTask(&tasks[21]);
    pthread_join(tasks[21].thread, NULL);
    CHECK(queue_length() == 0, "the record left with the task");
    run_vblank();

    /* The VBlank comes between the queueing and Wait(): the signal is kept */
    task_init(&tasks[22]);
    tasks[22].hold_wait = 1;
    pthread_create(&tasks[22].thread, NULL, once_main, &tasks[22]);
    pthread_mutex_lock(&tasks[22].m);
    while (!tasks[22].at_wait)
        pthread_cond_wait(&tasks[22].cv, &tasks[22].m);
    pthread_mutex_unlock(&tasks[22].m);
    run_vblank();
    pthread_mutex_lock(&tasks[22].m);
    CHECK(tasks[22].vb_signals == 1 && !tasks[22].blocked, "signalled before it waits");
    tasks[22].hold_wait = 0;
    pthread_cond_broadcast(&tasks[22].cv);
    pthread_mutex_unlock(&tasks[22].m);
    pthread_join(tasks[22].thread, NULL);
    CHECK(tasks[22].by_server == 1, "the signal sent before Wait() ends it");

    /* Something else wakes the task after the server took it, before the server's signal */
    task_init(&tasks[23]);
    pthread_create(&tasks[23].thread, NULL, once_main, &tasks[23]);
    wait_blocked(&tasks[23]);
    window.task = &tasks[23];
    window.armed = WINDOW_OTHER_SIGNAL;
    run_vblank();
    CHECK(!window.armed, "the server released the lock before its signals");
    pthread_join(tasks[23].thread, NULL);
    CHECK(tasks[23].both == 1, "both signals belong to the one WaitTOF()");

    /* Another task removes it after the server took it, before the server's signal */
    task_init(&tasks[24]);
    pthread_create(&tasks[24].thread, NULL, once_main, &tasks[24]);
    wait_blocked(&tasks[24]);
    window.task = &tasks[24];
    window.go = window.hook_enables = window.removed = 0;
    pthread_create(&remover, NULL, remover_main, &tasks[24]);
    window.armed = WINDOW_REMOVAL;
    run_vblank();
    CHECK(!window.armed, "the server released the lock before its signals");
    pthread_join(remover, NULL);
    pthread_join(tasks[24].thread, NULL);
    run_vblank();

    /* A task that queues while the server runs is woken by the next VBlank */
    task_init(&tasks[25]);
    task_init(&tasks[26]);
    pthread_create(&tasks[25].thread, NULL, once_main, &tasks[25]);
    wait_blocked(&tasks[25]);
    window.task = &tasks[26];
    window.armed = WINDOW_QUEUE;
    run_vblank();
    CHECK(!window.armed, "the server released the lock before its signals");
    pthread_join(tasks[25].thread, NULL);
    pthread_mutex_lock(&tasks[26].m);
    CHECK(tasks[26].vb_signals == 0, "a task that queues while the server runs waits for the next VBlank");
    pthread_mutex_unlock(&tasks[26].m);
    CHECK(queue_length() == 1, "it is still queued");
    run_vblank();
    pthread_join(tasks[26].thread, NULL);
    CHECK(tasks[26].by_server == 1 && queue_length() == 0, "woken by the next VBlank");
    CHECK(atomic_load(&records) == 20, "the records are used again");

    /* No record unused and no memory for one: it is in the stack, and the frame gets another use */
    queue_lock();
    unused = gfx.tof_free;
    unused.mlh_Head->mln_Pred = (struct MinNode *)&unused.mlh_Head;
    unused.mlh_TailPred->mln_Succ = (struct MinNode *)&unused.mlh_Tail;
    NEWLIST((struct List *)&gfx.tof_free);
    queue_unlock();
    no_memory = 1;
    task_init(&tasks[27]);
    pthread_create(&tasks[27].thread, NULL, once_main, &tasks[27]);
    wait_blocked(&tasks[27]);
    run_vblank();
    pthread_join(tasks[27].thread, NULL);
    CHECK(tasks[27].by_server == 1 && tasks[27].covered == 1, "woken by the VBlank, its frame overwritten");
    task_init(&tasks[28]);
    pthread_create(&tasks[28].thread, NULL, once_main, &tasks[28]);
    wait_blocked(&tasks[28]);
    park(&tasks[28]);
    model_RemTask(&tasks[28]);
    pthread_join(tasks[28].thread, NULL);
    CHECK(queue_length() == 0, "the record in the stack left with the task");
    run_vblank();
    no_memory = 0;
    queue_lock();
    CHECK(IsListEmpty(&gfx.tof_free), "a record in a stack is not kept for another task");
    queue_unlock();
    (void)unused;
#endif

    puts("fixed interleavings: pass");
}

/* ---------------- random interleavings ---------------- */

#define WAITERS 6
#define ROUNDS 1500
#define REMOVALS 60
#define DBUF_ROUNDS 600

static struct Task waiters[WAITERS], victims[REMOVALS];
static struct Task *targets[WAITERS];
static pthread_mutex_t tm = PTHREAD_MUTEX_INITIALIZER;
static atomic_int stop;
static atomic_ulong dbuf_done, other_signals;

static void *waiter_main(void *arg)
{
    struct Task *me = arg;
    int i;

    task_enter(me);
    for (i = 0; i < ROUNDS; i++)
        one_waittof(me);
    pthread_mutex_lock(&tm);
    targets[me - waiters] = NULL;
    pthread_mutex_unlock(&tm);
    model_RemTask(me);
    return NULL;
}

/* Late signals of other users of SIGF_SINGLE */
static void *other_main(void *arg)
{
    task_enter(arg);
    while (!atomic_load(&stop))
    {
        struct Task *task;

        pthread_mutex_lock(&tm);
        task = targets[rnd() % WAITERS];
        if (task)
        {
            Signal(task, SIGF_SINGLE);
            atomic_fetch_add(&other_signals, 1);
        }
        pthread_mutex_unlock(&tm);
        usleep(50 + rnd() % 400);
    }
    return NULL;
}

static void *remover_loop(void *arg)
{
    int i;

    task_enter(arg);
#if !defined(__AROSEXEC_SMP__)
    /* That build does not take the node of a removed task off the queue */
    return NULL;
#endif
    for (i = 0; i < REMOVALS; i++)
    {
        task_init(&victims[i]);
        pthread_create(&victims[i].thread, NULL, forever_main, &victims[i]);
        usleep(rnd() % 3000);
        park(&victims[i]);
        model_RemTask(&victims[i]);
        pthread_join(victims[i].thread, NULL);
    }
    return NULL;
}

/* Queues DBufInfos and gives the memory another use at the reply that returns them */
static void *owner_main(void *arg)
{
    int i;

    task_enter(arg);
    for (i = 0; i < DBUF_ROUNDS; i++)
    {
        int slot = i % NDBUF, which = 1 + rnd() % 3;
        struct DBufInfo *db = &dbufs[slot];

        dbuf_setup(slot, which & 1, (which >> 1) & 1);
        internal_QueueDBufInfo(db, GFX);
        pthread_mutex_lock(&ports[slot].m);
        while (ports[slot].replies < ports[slot].expect)
            pthread_cond_wait(&ports[slot].cv, &ports[slot].m);
        pthread_mutex_unlock(&ports[slot].m);
        pthread_mutex_lock(&dbm);
        dbuf_live[slot] = 0;
        pthread_mutex_unlock(&dbm);
        memset(db, 0xA5, sizeof(*db));
        atomic_fetch_add(&dbuf_done, 1);
    }
    return NULL;
}

static void *server_main(void *arg)
{
    task_enter(arg);
    while (!atomic_load(&stop))
    {
        run_vblank();
        usleep(150 + rnd() % 400);
    }
    return NULL;
}

static void stalled(int sig)
{
    static const char text[] = "CHECK FAILED: no progress: a task was not woken\n";

    (void)sig;
    if (write(2, text, sizeof(text) - 1) < 0)
        _exit(5);
    _exit(4);
}

static void random_runs(void)
{
    static struct Task helpers[4];
    pthread_t other, removals, owner, server;
    unsigned long calls = 0, by_server = 0, by_other = 0, both = 0, covered = 0, settled = 0;
    unsigned long stack_calls = 0;
    int i;

    stress = 1;
    for (i = 0; i < 4; i++)
        task_init(&helpers[i]);
    for (i = 0; i < WAITERS; i++)
    {
        task_init(&waiters[i]);
        targets[i] = &waiters[i];
    }
    pthread_create(&server, NULL, server_main, &helpers[0]);
    pthread_create(&other, NULL, other_main, &helpers[1]);
    pthread_create(&removals, NULL, remover_loop, &helpers[2]);
    pthread_create(&owner, NULL, owner_main, &helpers[3]);
    for (i = 0; i < WAITERS; i++)
        pthread_create(&waiters[i].thread, NULL, waiter_main, &waiters[i]);

    for (i = 0; i < WAITERS; i++)
        pthread_join(waiters[i].thread, NULL);
    pthread_join(removals, NULL);
    pthread_join(owner, NULL);
    atomic_store(&stop, 1);
    pthread_join(other, NULL);
    pthread_join(server, NULL);

    for (i = 0; i < WAITERS + REMOVALS; i++)
    {
        struct Task *task = i < WAITERS ? &waiters[i] : &victims[i - WAITERS];

        calls += task->calls; by_server += task->by_server; by_other += task->by_other;
        both += task->both; covered += task->covered; settled += task->settled;
        stack_calls += task->stack_calls;
    }
    CHECK(queue_length() == 0, "the queue is empty when every task is gone");
    CHECK(gfx.dbuf_pending == NULL, "no DBufInfo is left queued");
    CHECK(calls >= (unsigned long)WAITERS * ROUNDS && covered == stack_calls,
          "the frame of every WaitTOF() that had its record in the stack was overwritten");
#if defined(__AROSEXEC_SMP__)
    CHECK(no_memory == 1 ? stack_calls == calls && atomic_load(&records) == 0
                         : stack_calls < calls,
          "records in the stack only when there was no memory");
    CHECK(gfx.tof_taken == gfx.tof_signalled, "every task the server took was signalled");
    CHECK(atomic_load(&records) <= WAITERS + 1, "no more records than tasks that wait at one time");
#else
    CHECK(stack_calls == calls, "the node is in the stack");
#endif
    printf("random interleavings: pass (%u VBlanks, %lu WaitTOF: %lu by the VBlank, %lu by another signal, "
           "%lu by both, %lu waited for the server's signal, %lu with the record in the stack, "
           "%lu records allocated; %d tasks removed in WaitTOF; %lu DBufInfo; %lu other signals)\n",
           atomic_load(&vb_done), calls, by_server, by_other, both, settled, stack_calls,
           atomic_load(&records),
#if defined(__AROSEXEC_SMP__)
           REMOVALS,
#else
           0,
#endif
           atomic_load(&dbuf_done), atomic_load(&other_signals));
}

int main(int argc, char **argv)
{
    int i;

    NEWLIST(&GFX->TOF_WaitQ);
    GFX->ExecBase = &model_execbase;
#if defined(__AROSEXEC_SMP__)
    gfx.tof_ExecLockBase = &model_execlockbase;
    pthread_mutex_init(&gfx.tof_lock.m, NULL);
    NEWLIST((struct List *)&gfx.tof_free);
    gfx.tof_taskhook.h_Entry = (HOOKFUNC)TOF_TaskRemoved;
    gfx.tof_taskhook.h_Data = GFX;
#endif
    for (i = 0; i < NDBUF; i++)
    {
        pthread_mutex_init(&ports[i].m, NULL);
        pthread_cond_init(&ports[i].cv, NULL);
    }

    signal(SIGALRM, stalled);
    alarm(120);
    if (argc > 1 && !strncmp(argv[1], "random", 6))
    {
        no_memory = strcmp(argv[1], "random-stack") ? 2 : 1;
        random_runs();
    }
    else
        directed();
    return 0;
}
'''


def program(parts):
    return "\n".join((
        PREFIX,
        parts["helpers"],
        "#define SysBase (GfxBase->ExecBase)",
        parts["tasks"],
        "static void WaitTOF(struct GfxBase *GfxBase)\n{",
        parts["waittof"],
        "}",
        "#undef SysBase",
        parts["server"],
        HARNESS,
    ))


def build(cc, directory, name, parts, flags):
    source = directory / (name + ".c")
    binary = directory / name
    source.write_text(program(parts), encoding="latin-1")
    subprocess.run([cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", "-pthread", *flags, "-o", str(binary), str(source)],
                   check=True)
    return binary


def run(binary, argument):
    environment = dict(os.environ, TSAN_OPTIONS="halt_on_error=1:exitcode=66:second_deadlock_stack=1")
    try:
        return subprocess.run([str(binary), argument], env=environment, timeout=180,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    except subprocess.TimeoutExpired:
        sys.exit("%s %s: no end after 180 s" % (binary.name, argument))


def mutate(parts, part, changes, title):
    mutant = dict(parts)
    for old, new in changes:
        assert mutant[part].count(old) == 1, title
        mutant[part] = mutant[part].replace(old, new)
    return mutant


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--keep", type=Path, help="directory for the generated programs")
    parser.add_argument("--random-runs", type=int, default=3)
    arguments = parser.parse_args()

    parts = sources()
    builds = {"SMP": ["-D__AROSEXEC_SMP__"], "UP": []}
    with tempfile.TemporaryDirectory(prefix="waittof-queue-host.") as temporary:
        directory = arguments.keep or Path(temporary)
        directory.mkdir(parents=True, exist_ok=True)

        for name, flags in builds.items():
            binary = build(arguments.cc, directory, "tof_" + name.lower(), parts,
                           flags + ["-fsanitize=thread"])
            runs = ["fixed"] + ["random"] * arguments.random_runs
            if name == "SMP":
                runs.append("random-stack")
            for argument in runs:
                result = run(binary, argument)
                if result.returncode or "ThreadSanitizer" in result.stderr:
                    sys.stderr.write(result.stdout + result.stderr)
                    sys.exit("%s build, %s interleavings: FAILED (exit %d)"
                             % (name, argument, result.returncode))
                print("%s build, %s" % (name, result.stdout.strip()))

        for number, (title, part, changes, modes, expected) in enumerate(MUTATIONS):
            mutant = mutate(parts, part, changes, title)
            for name in modes:
                binary = build(arguments.cc, directory, "mutant%d_%s" % (number, name.lower()),
                               mutant, builds[name])
                result = run(binary, "fixed")
                if result.returncode != 3 or ("CHECK FAILED: " + expected) not in result.stderr:
                    sys.stderr.write(result.stdout + result.stderr)
                    sys.exit("%s build: the model does not notice that %s (exit %d)"
                             % (name, title, result.returncode))
                print("%s build, mutation noticed: %s -> %s" % (name, title, expected))

        title, part, changes = LATE_LOOK
        binary = build(arguments.cc, directory, "mutant_late_smp", mutate(parts, part, changes, title),
                       builds["SMP"] + ["-fsanitize=thread"])
        for attempt in range(5):
            result = run(binary, "random-stack")
            if ("ThreadSanitizer: data race" in result.stderr and "scribble" in result.stderr
                    and "TOF_VBlank" in result.stderr):
                break
        else:
            sys.stderr.write(result.stdout + result.stderr)
            sys.exit("SMP build: no data race reported when %s" % title)
        print("SMP build, mutation noticed: %s -> data race with the frame's next use" % title)

    print("PASS")


if __name__ == "__main__":
    main()
