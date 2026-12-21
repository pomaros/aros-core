#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""A CPU that dispatches one task offers one it leaves to an idle CPU.

Runs the block of core_Dispatch() and the Apple CPU choice taken from the
sources, with modeled lists, CPUs and affinity. HOST only."""
import subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[5]
native = (ROOT / 'arch/aarch64-native/kernel/kernel_scheduler.c').read_text()
apple = (ROOT / 'arch/aarch64-apple/kernel/kernel_scheduler.c').read_text()
start = native.index('#ifdef CORE_SCHEDULER_LEFT_TARGET\n    /*\n     * Several tasks')
block = native[start:native.index('#endif', start) + 7]
start = apple.index('static int idle_cpu_for(struct Task *task,unsigned self)\n{')
choice = apple[start:apple.index('\n}\n', start) + 3]

HEAD = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#define AROS_APPLE_SMP_MAX_CPUS 8
#define STALL_OFFER 5
#define core_Trace(event, task, cpu, flags) (offered = (task))
struct IntETask { uintptr_t iet_CpuNumber; };
struct Task { struct Task *next; uint32_t mask; struct IntETask et; };
struct { struct Task *TaskReady; } base, *SysBase = &base;
static struct Task *offered; static uint32_t idle;
#define GetHead(l) (*(l))
#define GetSucc(t) ((t)->next)
#define GetIntETask(t) (&(t)->et)
static uint32_t AROSAppleSMPOnlineMask(void) { return 0xff; }
static int AROSCPUIdle(unsigned c) { return idle >> c & 1; }
static unsigned AROSCPUCapacity(unsigned c) { return c < 4 ? 714 : 1024; }
static int core_AffinityMatch(struct Task *t, uint32_t m) { return (t->mask & m) != 0; }
#define CORE_SCHEDULER_LEFT_TARGET(task,cpu) idle_cpu_for(task,(unsigned)(cpu))
'''
TAIL = r'''
static int dispatch(struct Task *newtask, int cpunum) { int kick = -1; offered = NULL;
''' + '%s' + r'''
 return kick; }
int main(void)
{
    struct Task ran = {0}, any = {NULL, 0xff, {5}}, home = {&any, 1, {0}};
    base.TaskReady = &home;
    idle = 0xfe;                       /* the last CPU among equals, past a home task */
    assert(dispatch(&ran, 0) == 5 && offered == &any);
    idle = 0x0e;                       /* only efficiency cores */
    assert(dispatch(&ran, 0) == 1);
    idle = 0x01;                       /* itself only */
    assert(dispatch(&ran, 0) == -1 && !offered);
    idle = 0;
    assert(dispatch(&ran, 0) == -1);
    idle = 0xfe;                       /* it took nothing: it stays idle and offers nothing */
    assert(dispatch(NULL, 0) == -1);
    home.next = NULL;                  /* a home task goes nowhere */
    assert(dispatch(&ran, 0) == -1);
    base.TaskReady = NULL;
    assert(dispatch(&ran, 0) == -1);
    puts("PASS left task offer");
}
'''
def run(name, body, choice, good):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / 't.c').write_text(HEAD + choice + TAIL.replace('%s', body))
        subprocess.run(['clang', '-O1', '-g', '-fsanitize=address,undefined', '-w', str(d / 't.c'), '-o', str(d / 't')], check=True)
        r = subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=20)
        assert (r.returncode == 0) == good, (name, r.stdout, r.stderr)
        print('PASS' if good else 'REJECTED', name)
run('actual', block, choice, True)
run('head-only', block.replace('(struct Task *)GetSucc(left)', 'NULL'), choice, False)
run('any-cpu', block, choice.replace('!AROSCPUIdle(cpu) ||', ''), False)
