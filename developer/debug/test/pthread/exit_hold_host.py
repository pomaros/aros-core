#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1
"""Exercise ExitHold, final notification and join in deterministic orders.

A worker can observe threads_release before the exit loop reaches its slot.
Model that interleaving by running completion between the store and the scan.
The opposite order wakes a worker already in Wait. No host threads or timers.
"""

from pathlib import Path
import subprocess
import tempfile

SRC = Path(__file__).resolve().parents[4] / "compiler/pthread"

HOST = r'''
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#define TRUE 1
#define SIGF_PARENT 1
#define SIGBREAKF_CTRL_C 2
#define PTHREAD_CANCELED ((void *)-1)
#define PTHREAD_CANCEL_DISABLE 2
typedef unsigned long ULONG;
struct Task { int live; };
typedef struct {
    struct Task *task, *parent, *waiter;
    int cancelstate, stopped, held, finished, detached;
    void *ret;
    jmp_buf jmp;
} ThreadInfo;
static struct Task worker, parent;
static ThreadInfo slot, *threads[] = { NULL, &slot };
static int thread_sem, threads_used = 2, threads_release, __pthread_exiting;
static int ticks, wakes, replies, early, timeout;
static void ObtainSemaphore(int *sem) { assert(!*sem); *sem = 1; }
static void ReleaseSemaphore(int *sem) { assert(*sem); *sem = 0; }
static void ClearThreadInfo(ThreadInfo *inf) { memset(inf, 0, sizeof(*inf)); }
static void Signal(struct Task *t, int sig) {
    assert(thread_sem && t->live);
    if (t == &parent) { assert(sig == SIGF_PARENT); replies++; }
    else { assert(t == &worker && sig == SIGBREAKF_CTRL_C && threads_release); wakes++; }
}
static void Forbid(void) { assert(!"tracked"); }
static void finish(void) {
    ThreadInfo *inf = &slot;
    struct Task *waiter;
    const int tracked = 1;
    ObtainSemaphore(&thread_sem);
    @FINISH@
    assert(!waiter && !thread_sem);
    worker.live = 0;
}
static int collect(void **value_ptr) {
    ThreadInfo *inf = &slot;
    struct Task *task = &worker;
    ObtainSemaphore(&thread_sem);
    inf->waiter = &parent;
    @JOIN@
}
static void join_once(void) {
    void *ret = NULL;
    assert(collect(&ret) == 0 && ret == PTHREAD_CANCELED && !thread_sem);
}
static void publish(void) { @PUBLISH@ }
static void notify(void) {
    ThreadInfo *inf;
    int i;
    @NOTIFY@
}
static void Delay(int n) {
    assert(n == 1 && !thread_sem && slot.held && !slot.waiter);
    assert(++ticks <= EXIT_START_TICKS);
    if (!timeout) {
        __pthread_exiting = 1;
        publish();
    }
}
static void Wait(int sig) {
    assert(!thread_sem && sig == SIGBREAKF_CTRL_C && !threads_release);
    if (early) join_once();
    publish();
    notify();
    assert(wakes == 1);
}
@HOLD@
static void exercise(int before_scan, int early_join, int expiry) {
    worker.live = parent.live = 1;
    wakes = replies = ticks = threads_release = 0;
    early = early_join;
    timeout = expiry;
    __pthread_exiting = !before_scan;
    slot.task = &worker;
    slot.parent = slot.waiter = &parent;
    if (setjmp(slot.jmp) == 0)
        ExitHold(&slot);
    assert(!thread_sem && replies == 1 && !slot.waiter && slot.stopped);
    assert(slot.cancelstate == PTHREAD_CANCEL_DISABLE);
    assert(ticks == (expiry ? EXIT_START_TICKS : before_scan));
    if (expiry) assert(!slot.held && !threads_release);
    finish();
    if (before_scan && !expiry) notify();
    assert(wakes == !before_scan);
    if (!early_join) join_once();
    assert(!slot.parent && !slot.task && !thread_sem);
}
int main(void) {
    exercise(1, 0, 0);  /* completion before scan */
    exercise(0, 0, 0);  /* join after completion */
    exercise(0, 1, 0);  /* join while held */
    exercise(1, 0, 1);  /* no program exit in this library */
    puts("PASS exit hold: early finish, late join, held join, timeout");
}
'''


def between(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


def source():
    lib = (SRC / "pthread.c").read_text()
    create = (SRC / "pthread_create.c").read_text()
    join = (SRC / "pthread_join.c").read_text()
    ticks = between(lib, "#define EXIT_START_TICKS", "\n")
    release = between(lib, "__atomic_store_n(&threads_release, 1,", "\n    }") + "\n    }"
    store, scan = release.split(";", 1)
    unlock = "ReleaseSemaphore(&thread_sem);"
    parts = {
        "FINISH": between(create, "waiter = inf->waiter;", unlock) + unlock,
        "JOIN": between(join, "if (inf->held", "\n}"),
        "PUBLISH": store + ";",
        "NOTIFY": scan,
        "HOLD": between(lib, "static void __attribute__((noreturn)) ExitHold(",
                        "void __pthread_ExitPoint"),
    }
    text = ticks + "\n" + HOST
    for name, body in parts.items():
        text = text.replace("@" + name + "@", body)
    return text


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "host.c"
        path.write_text(source())
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", path, "-o", path.with_suffix("")],
                       check=True)
        subprocess.run([path.with_suffix("")], check=True, timeout=10)
