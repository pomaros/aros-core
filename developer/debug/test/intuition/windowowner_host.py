#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""HOST test: the windows of a task that ends (TaskExitWindows() and the list
of owned windows, compiled from the source with pthreads)."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[4]


def function(text, start):
    begin = text.index(start)
    return text[begin:text.index("\n}\n", begin) + 3]


def main():
    idcmp = (ROOT / "rom/intuition/modifyidcmp.c").read_text(encoding="latin-1")
    support = (ROOT / "rom/intuition/inputhandler_support.c").read_text(encoding="latin-1")
    hook = function(support, "AROS_UFH3S(void, TaskExitWindows,")
    detach = "            if (!OrphanWindow(window, task, IntuitionBase))"
    assert hook.count(detach) == 1
    # A window given to another task after the search began.
    hook = hook.replace(detach, "            handover(window);\n" + detach)
    owners = idcmp[idcmp.index("static void LockOwners("):idcmp.index("/* Called where the program's port is known")]
    source = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void *APTR; typedef uint32_t ULONG; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define __AROSEXEC_SMP__ 1
struct Task { char pad[16]; };
struct MsgPort { int mp_Flags; void *mp_SigTask; };
struct Window { struct Window *NextWindow; struct MsgPort *UserPort; };
struct IntWindow { struct Window window; ULONG specialflags; struct Task *portowner; struct IntWindow *nextowned; };
struct Screen { struct Screen *NextScreen; struct Window *FirstWindow; };
struct IntuitionBase { struct Screen *FirstScreen; struct IntWindow *OwnedWindows; ULONG OrphanWindows;
    APTR PortOwnerKernelBase; pthread_mutex_t PortOwnerLock; };
struct Hook { void *h_Data; };
struct TaskNotifyMsg { int tnm_Action; };
#define TNA_REMOVED 2
#define SPFLAG_ORPHAN 1024
#define PF_ACTION 3
#define PA_SIGNAL 0
#define GetPrivIBase(b) (b)
#define IW(w) ((struct IntWindow *)(w))
#define KernelBase GetPrivIBase(IntuitionBase)->PortOwnerKernelBase
#define SPINLOCK_MODE_WRITE 1
#define KrnSpinLock(l, f, m) assert(!pthread_mutex_lock(l))
#define KrnSpinUnLock(l) assert(!pthread_mutex_unlock(l))
static _Thread_local int disabled;
#define Disable() (++disabled)
#define Enable() (--disabled)
#define AROS_UFHA(type, name, reg) type name
#define AROS_UFH3S(ret, name, a, b, c) static ret name(a, b, c)
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
static int locks;
static ULONG LockIBase(ULONG n) { assert(!disabled); locks++; return n; }
static void UnlockIBase(ULONG n) { (void)n; }
static void handover(struct Window *window);
void SetPortOwner(struct Window *, struct Task *, struct IntuitionBase *);
''' + owners + function(idcmp, "static void RecordPortOwner(") + hook + r'''
static struct IntuitionBase base = { .PortOwnerKernelBase = &base, .PortOwnerLock = PTHREAD_MUTEX_INITIALIZER };
static struct IntWindow w[8];
static struct Task tasks[512];
static struct Window *given; static struct MsgPort *newport;
static void handover(struct Window *window)
{
    if (window == given) { given = NULL; window->UserPort = newport; RecordPortOwner(window, &base); }
}
static void *stress(void *p)
{
    for (int i = 0; i < 50000; i++) {
        SetPortOwner(p, &tasks[i % 512], &base);
        OwnsWindow(&tasks[511], &base);
        if (i & 1) assert(OrphanWindow(p, &tasks[i % 512], &base));
    }
    SetPortOwner(p, NULL, &base);
    return NULL;
}
int main(void)
{
    struct Hook hook = { &base };
    struct TaskNotifyMsg removed = { TNA_REMOVED }, other = { 1 };
    struct Task *a = &tasks[0], *b = &tasks[1];
    struct MsgPort pa = { PA_SIGNAL, a }, pb = { PA_SIGNAL, b }, soft = { 1, a };
    struct Screen screen = { NULL, &w[0].window };
    pthread_t t[8];

    base.FirstScreen = &screen;
    for (int i = 0; i < 2; i++) w[i].window.NextWindow = &w[i + 1].window;
    w[0].window.UserPort = &pa; w[1].window.UserPort = &pb; w[2].window.UserPort = &pa;
    for (int i = 0; i < 3; i++) { RecordPortOwner(&w[i].window, &base); RecordPortOwner(&w[i].window, &base); }

    /* a task without a window never takes IntuitionBase's lock */
    for (int i = 2; i < 512; i++) TaskExitWindows(&hook, &tasks[i], &removed);
    TaskExitWindows(&hook, a, &other);
    assert(!locks && !base.OrphanWindows);

    /* its windows, and only they, lose their port */
    TaskExitWindows(&hook, a, &removed);
    assert(locks == 1 && base.OrphanWindows);
    assert(!w[0].window.UserPort && w[0].specialflags == SPFLAG_ORPHAN && !w[0].portowner);
    assert(!w[2].window.UserPort && w[2].specialflags == SPFLAG_ORPHAN);
    assert(w[1].window.UserPort == &pb && w[1].portowner == b && !w[1].specialflags);
    TaskExitWindows(&hook, a, &removed);
    assert(locks == 1);

    /* a window another task takes over meanwhile keeps its port */
    memset(&w[0].specialflags, 0, sizeof w[0].specialflags);
    w[0].window.UserPort = &pa; RecordPortOwner(&w[0].window, &base);
    given = &w[0].window; newport = &pb;
    TaskExitWindows(&hook, a, &removed);
    assert(!given && w[0].window.UserPort == &pb && w[0].portowner == b && !w[0].specialflags);

    /* a port that signals no task has no owner */
    w[0].window.UserPort = &soft; RecordPortOwner(&w[0].window, &base);
    assert(!w[0].portowner);
    SetPortOwner(&w[1].window, NULL, &base);
    assert(!base.OwnedWindows);

    for (int i = 0; i < 8; i++) assert(!pthread_create(&t[i], NULL, stress, &w[i]));
    for (int i = 0; i < 8; i++) assert(!pthread_join(t[i], NULL));
    assert(!base.OwnedWindows && !disabled);
    puts("windowowner_host PASS");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="windowowner_host.") as temp:
        path = pathlib.Path(temp) / "test.c"
        path.write_text(source, encoding="latin-1")
        for sanitizer in ("address,undefined", "thread"):
            program = path.with_suffix("." + sanitizer[:4])
            subprocess.run(["clang", "-std=gnu11", "-O1", "-g", "-Wall", "-Werror", "-fsanitize=" + sanitizer,
                            str(path), "-o", str(program)], check=True)
            subprocess.run([str(program)], check=True, timeout=120)


if __name__ == "__main__":
    main()
