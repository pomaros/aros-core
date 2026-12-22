#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1
"""Launch tasks with TaskLaunch() of rom/exec/newaddtask.c off-target.

In the SMP build another CPU runs the task the moment it is ready: it ends,
RemTask() takes it out of task.resource's list and its memory is freed, all
before TaskLaunch() goes on. AddressSanitizer then sees any later use of the
task, and the list must be empty afterwards. The three mutants are the parts
of the code this replaced; each has to fail for its own reason.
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
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int BOOL; typedef int8_t BYTE; typedef uint32_t ULONG; typedef void *APTR;
#define TRUE 1
#define FALSE 0
#define TS_INVALID 0
#define TS_RUN 2
#define TS_READY 3
#define EXECF_CPUAffinity 1
#define DADDTASK(...) do { } while (0)
struct Node { BYTE ln_Pri; };
struct IntETask { ULONG *iet_CpuAffinity; };
struct Task { struct Node tc_Node; int tc_State; union { void *tc_ETask; } tc_UnionETask; };
struct Hook { int dummy; };
struct ExecBase { int IntFlags; int TaskReady; };
static struct ExecBase base, *SysBase = &base;
static struct Task self = { .tc_State = TS_RUN };
static int registered, launched, rescheduled, disabled;
static ULONG scheduled;
#define PrivExecBase(b) (b)
#define IntETask(e) ((struct IntETask *)(e))
#define GET_THIS_TASK (&self)
#define CALLHOOKPKT(hook, task, arg) do { assert(!launched); registered++; } while (0)
static void Reschedule(void) { assert(launched); rescheduled++; }
#ifdef __AROSEXEC_SMP__
static int KrnGetCPUNumber(void) { return 0; }
static int KrnGetCPUCount(void) { return 8; }
static int KrnCPUInMask(int cpu, ULONG *m) { return !m || (*m >> cpu & 1); }
static void KrnGetCPUMask(int cpu, void *m) { *(ULONG *)m |= 1U << cpu; }
static void KrnScheduleCPU(void *m) { assert(launched); scheduled = *(ULONG *)m; }
static void Exec_PublishTask(struct Task *t, struct ExecBase *b) { (void)t; (void)b; }
static void krnSysCallReschedTask(struct Task *t, int state)
{
    assert(state == TS_READY && t->tc_State == TS_INVALID);
    launched++;
    if (registered) registered--;       /* RemTask() */
    free(IntETask(t->tc_UnionETask.tc_ETask)->iet_CpuAffinity);
    free(t->tc_UnionETask.tc_ETask);
    free(t);
}
#else
static void Disable(void) { disabled++; }
static void Enable(void) { disabled--; }
static void Enqueue(int *list, struct Node *n) { (void)list; (void)n; assert(disabled); launched++; }
#endif
@CODE@
static void launch(int pri, int flags, ULONG affinity)
{
    static struct Hook hook;
    struct Task *t = calloc(1, sizeof(*t));
    struct IntETask *e = calloc(1, sizeof(*e));
    registered = launched = rescheduled = 0; scheduled = 0;
    base.IntFlags = flags;
    if (affinity) { e->iet_CpuAffinity = malloc(4); *e->iet_CpuAffinity = affinity; }
    t->tc_Node.ln_Pri = pri; t->tc_UnionETask.tc_ETask = e;
    TaskLaunch(t, &hook);
    assert(launched == 1 && !disabled);
#ifdef __AROSEXEC_SMP__
    assert(registered == 0);
#else
    assert(registered == 1);
    free(e->iet_CpuAffinity); free(e); free(t);
#endif
}
int main(void)
{
    launch(0, 0, 0);  assert(!rescheduled && !scheduled);
    launch(5, 0, 0);  assert(rescheduled == 1 && !scheduled);
#ifdef __AROSEXEC_SMP__
    launch(5, EXECF_CPUAffinity, 0x81); assert(rescheduled == 1 && !scheduled);
    launch(5, EXECF_CPUAffinity, 0xf0); assert(!rescheduled && scheduled == 0xf0);
#endif
    return 0;
}
'''
HOOK = '''    if (plHook)
    {
        DADDTASK("TaskLaunch: Calling pre-launch hook\\n");
        CALLHOOKPKT(plHook, task, 0);
    }
'''
READY = "    krnSysCallReschedTask(task, TS_READY);\n"
MUTANTS = {
    "hook-after-ready": (HOOK + READY, READY + HOOK, "Assertion failed: (!launched)"),
    "priority-after-ready": ("pri > current->", "task->tc_Node.ln_Pri > current->", "heap-use-after-free"),
    "mask-after-ready": ("KrnScheduleCPU(mask);", "KrnScheduleCPU(iet->iet_CpuAffinity);", "heap-use-after-free"),
}


def main() -> int:
    text = (ROOT / "rom/exec/newaddtask.c").read_text(encoding="latin-1")
    start = text.index("#if defined(__AROSEXEC_SMP__)\nstatic void TaskLaunch(")
    code = text[start:text.index("/*****", start)]
    failed = False
    with tempfile.TemporaryDirectory(prefix="task-launch.") as temp:
        def run(name, smp, source):
            path = Path(temp) / name
            path.with_suffix(".c").write_text(HOST.replace("@CODE@", source), encoding="latin-1")
            subprocess.run(["/usr/bin/clang", "-std=gnu11", "-O1", "-g", "-Wall", "-Werror",
                            "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-but-set-variable",
                            "-fsanitize=address,undefined",
                            *(["-D__AROSEXEC_SMP__"] if smp else []),
                            str(path.with_suffix(".c")), "-o", str(path)], check=True)
            result = subprocess.run([str(path)], capture_output=True, text=True)
            return result.returncode, result.stdout + result.stderr

        for name, smp in (("smp", True), ("up", False)):
            code_, out = run(name, smp, code)
            print(f"{name}: {'PASS' if not code_ else 'FAIL'}", out[-400:] if code_ else "")
            failed |= bool(code_)
        for name, (old, new, why) in MUTANTS.items():
            if code.count(old) != 1:
                raise SystemExit(f"{name}: source does not match")
            code_, out = run(name, True, code.replace(old, new))
            caught = code_ != 0 and why in out
            print(f"{name}: {'rejected' if caught else 'NOT REJECTED'}")
            failed |= not caught
    print("task-launch result=" + ("FAIL" if failed else "PASS"))
    return failed


if __name__ == "__main__":
    raise SystemExit(main())
