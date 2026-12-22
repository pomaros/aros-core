#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1
"""Run RunDestructors() of compiler/pthread/pthread_create.c off-target.

The destructor is the one of a Rust thread_local: it marks its key with 1
while the value is destroyed. A thread stopped or ended again inside it comes
back through its jump point; no destructor may then be called with that mark,
and the key semaphore must be released exactly once. The version before this
test existed fails it (--mutant).
"""

from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]

HOST = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define THREAD_RUNNING 0
#define THREAD_DESTRUCTORS 1
#define THREAD_DESTRUCTED 2
#define PTHREAD_KEYS_MAX 8
#define PTHREAD_DESTRUCTOR_ITERATIONS 4
#define PTHREAD_CANCEL_ENABLE 1
#define PTHREAD_CANCEL_DISABLE 2
typedef struct {
    jmp_buf jmp; void *tlsvalues[PTHREAD_KEYS_MAX];
    int cancelstate, ending, tlskey, tlspass; BOOL stopped;
} ThreadInfo;
static struct { int used; void (*destructor)(void *); } tlskeys[PTHREAD_KEYS_MAX];
static volatile BOOL __pthread_exiting;
static int tls_sem, held;
static void ObtainSemaphoreShared(int *s) { (void)s; held++; }
static void ReleaseSemaphore(int *s) { (void)s; assert(held > 0); held--; }
@CODE@
enum { NOTHING, STOP, PTHREAD_EXIT };
static ThreadInfo info;
static int action, plain, rust, again;
static void again_destructor(void *v) { if (again++ < 2) info.tlsvalues[4] = v; }
static void plain_destructor(void *v) { assert(v == &plain); plain++; }
static void rust_destructor(void *v)
{
    assert(v == &rust);          /* never the mark */
    assert(info.cancelstate == PTHREAD_CANCEL_DISABLE);
    rust++;
    info.tlsvalues[2] = (void *)1;
    if (action == STOP) { info.stopped = TRUE; longjmp(info.jmp, 1); }
    if (action == PTHREAD_EXIT) longjmp(info.jmp, 1);
    info.tlsvalues[2] = NULL;
}
static int each;
static void exit_destructor(void *v) { (void)v; each++; longjmp(info.jmp, 1); }
static void end(int what, int exiting)
{
    memset(&info, 0, sizeof(info));
    info.cancelstate = PTHREAD_CANCEL_ENABLE;
    action = what; __pthread_exiting = exiting;
    plain = rust = again = held = 0;
    info.tlsvalues[2] = &rust; info.tlsvalues[3] = &plain; info.tlsvalues[4] = &again;
    setjmp(info.jmp);
    RunDestructors(&info);
    RunDestructors(&info);       /* once more past them: nothing */
    assert(!held);
}
int main(void)
{
    tlskeys[2].used = tlskeys[3].used = tlskeys[4].used = 1;
    tlskeys[2].destructor = rust_destructor;
    tlskeys[3].destructor = plain_destructor;
    tlskeys[4].destructor = again_destructor;
    end(NOTHING, 0);      assert(rust == 1 && plain == 1 && again == 3 && !info.tlsvalues[4]);
    end(STOP, 0);         assert(rust == 1 && plain == 0);
    end(PTHREAD_EXIT, 0); assert(rust == 1 && plain == 1 && !info.tlsvalues[2]);
    end(NOTHING, 1);      assert(rust == 0 && plain == 0);
    /* Every key's destructor ends the thread: none is left out, however many. */
    memset(&info, 0, sizeof(info)); __pthread_exiting = 0;
    for (int i = 0; i < PTHREAD_KEYS_MAX; i++) {
        tlskeys[i].used = 1; tlskeys[i].destructor = exit_destructor; info.tlsvalues[i] = &each;
    }
    setjmp(info.jmp);
    RunDestructors(&info);
    assert(each == PTHREAD_KEYS_MAX && !held);
    puts("thread-end result=PASS destructors=once stop=honoured semaphore=released");
}
'''
OLD = r'''
static void RunDestructors(ThreadInfo *inf)
{
    int i, j, foundkey = TRUE;
    inf->cancelstate = PTHREAD_CANCEL_DISABLE;
    ObtainSemaphoreShared(&tls_sem);
    for (j = 0; !__pthread_exiting && foundkey && j < PTHREAD_DESTRUCTOR_ITERATIONS; j++) {
        foundkey = FALSE;
        for (i = 0; i < PTHREAD_KEYS_MAX; i++)
            if (tlskeys[i].used && tlskeys[i].destructor && inf->tlsvalues[i]) {
                void *oldvalue = inf->tlsvalues[i];
                inf->tlsvalues[i] = NULL;
                tlskeys[i].destructor(oldvalue);
                foundkey = TRUE;
            }
    }
    ReleaseSemaphore(&tls_sem);
}
'''


def main() -> int:
    source = (ROOT / "compiler/pthread/pthread_create.c").read_text(encoding="latin-1")
    code = OLD if "--mutant" in sys.argv else \
        re.search(r"^static void RunDestructors\(.*?^}\n", source, re.S | re.M).group(0)
    with tempfile.TemporaryDirectory(prefix="thread-end.") as temp:
        test = Path(temp) / "test.c"
        test.write_text(HOST.replace("@CODE@", code), encoding="latin-1")
        program = Path(temp) / "test"
        subprocess.run(["/usr/bin/clang", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", str(test), "-o", str(program)], check=True)
        return subprocess.run([str(program)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
