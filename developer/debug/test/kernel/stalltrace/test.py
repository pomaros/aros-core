#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Exercise the actual recorder, capture protocol and text report on the host."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from analyze import parse, percentile

here = Path(__file__).resolve().parent
root = here.parents[4]
command = (root / "workbench/c/StallTrace.c").read_text()
control = command[command.index("static BOOL capture("):command.index("static void names(")]
report = command[command.index("static void names("):command.index("#define CALLS")]
fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <stdlib.h>
typedef unsigned ULONG;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
struct Task { unsigned id; struct { int ln_Pri; const char *ln_Name; } tc_Node; };
static _Thread_local unsigned core;
static _Thread_local uint64_t stamp;
static unsigned reads, running;
#define GetCPUNumber() core
#define CORE_SCHEDULER_TIME_AVAILABLE() 1
#define CORE_SCHEDULER_TIME_US() (__atomic_fetch_add(&reads,1,__ATOMIC_RELAXED),stamp)
#define GetETask(t) (t)
#define GetETaskID(t) ((t)->id)
#define CORE_SCHEDULER_READ_NAME(src,dst,n) snprintf(dst,n,"%s",src)
#include "stalltrace.h"

''' + control + report + r'''
static void *writer(void *arg)
{
    core = (unsigned)(uintptr_t)arg;
    while (__atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
        stamp++;
        core_Trace(STALL_IDLE, NULL, 0, 0);
    }
    return NULL;
}
int main(void)
{
    struct Task a = {7, {-5, "wake.ping"}}, b = {7 + STALL_PENDING, {1, "other"}}, c = {9, {3, "holder"}};
    struct StallTrace *t = &core_SchedulerTrace;
    static struct StallLog out[STALL_CPUS];
    core_Trace(STALL_IDLE, NULL, 0, 0);
    assert(!reads);
    assert(!capture(t,0,1,0,out));
    assert(capture(t,1,0,10,NULL));
    assert(!capture(t,1,0,0,NULL));
    assert(!capture(t,0,0,0,out));
    stamp=13; core_Trace(STALL_WAKE,&a,3,2);
    core=1; stamp=23; core_Trace(STALL_RUN,&a,2,0);
    stamp=24; core_Trace(STALL_RUN,&a,2,0);
    core_Trace(STALL_WAKE,&a,3,2);
    core_Trace(STALL_RUN,&a,2,0);
    core_Trace(STALL_WAKE,&a,3,2);
    core_Trace(STALL_CANCEL,&a,4,0);
    stamp=50; core_Trace(STALL_RUN,&a,2,0);
    core_Trace(STALL_WAKE,&a,3,2);
    core_Trace(STALL_WAKE,&b,3,2);
    stamp=90; core_Trace(STALL_RUN,&a,2,0);
    stamp=49; core_Trace(STALL_RUN,&b,2,0);
    core_Trace(STALL_WAKE,&a,3,2);
    assert(capture(t,0,1,0,out));
    assert(out[1].matched==2 && out[1].total==10 && out[1].longest==10);
    assert(out[1].cancelled==1 && out[1].collisions==1 && out[1].backwards==1);
    assert(out[1].bins[0]==1 && out[1].bins[4]==1 && out[1].written==1);
    assert(out[1].events[0].source==0 && out[1].events[0].priority==-5);
    assert(out[1].events[0].flags & STALL_MATCH);
    report(out,0);
    assert(capture(t,1,0,0,NULL));
    stamp=91; core_Trace(STALL_RUN,&a,2,0);
    for (unsigned i=0;i<STALL_ENTRIES+1;i++) {
        stamp++; core_Trace(STALL_SWITCH,&a,3,1);
    }
    assert(capture(t,0,1,0,out));
    assert(!out[1].matched && out[1].written==STALL_ENTRIES+2);
    assert(out[1].events[1].us==stamp);
    assert(capture(t,0,0,0,out));
    /* What held the CPU before each decision: idle, then a task */
    assert(capture(t,1,0,0,NULL));
    core=2; stamp=100; core_Trace(STALL_IDLE,NULL,0,0);
    stamp=105; core_Trace(STALL_IDLE,NULL,0,0);
    stamp=106; core_Trace(STALL_WAKE,&a,3,2);
    stamp=110; core_Trace(STALL_RUN,&a,2,0);
    stamp=111; core_Trace(STALL_WAKE,&b,3,2);
    stamp=150; core_Trace(STALL_RUN,&b,2,0);
    assert(capture(t,0,1,0,out));
    assert(out[2].written==6 && !(out[2].events[0].flags & STALL_PREV));
    assert(out[2].events[1].flags==(STALL_PREV|STALL_IDLED) && out[2].events[1].prev_us==5);
    assert(out[2].events[3].flags==(STALL_PREV|STALL_IDLED|STALL_MATCH));
    assert(out[2].events[3].prev==0 && out[2].events[3].prev_us==10 && out[2].events[3].delay==4);
    assert(out[2].events[5].flags==(STALL_PREV|STALL_MATCH) && out[2].events[5].prev==7);
    assert(out[2].events[5].prev_priority==-5 && out[2].events[5].prev_us==40);
    assert(!strcmp(out[2].names[7].text,"other") && out[2].names[7].task==b.id);
    assert(capture(t,1,0,30,NULL));
    /* START forgets the decision before it: none to report yet */
    stamp=200; core_Trace(STALL_RUN,&b,2,0);
    stamp=201; core_Trace(STALL_WAKE,&a,3,2);
    stamp=260; core_Trace(STALL_RUN,&a,2,0);
    assert(capture(t,0,1,0,out));
    /* Filtered out, a decision still says what the CPU does next. The two
     * IDs share a name slot: the retained task's label wins. */
    assert(out[2].written==1 && out[2].events[0].prev==b.id && out[2].events[0].prev_us==60);
    assert(out[2].events[0].delay==59 && out[2].events[0].prev_priority==1);
    assert(out[2].names[7].task==7 && !strcmp(out[2].names[7].text,"wake.ping"));
    core=3; assert(capture(t,1,0,30,NULL));
    stamp=300; core_Trace(STALL_RUN,&c,2,0);
    stamp=301; core_Trace(STALL_WAKE,&a,3,2);
    stamp=340; core_Trace(STALL_RUN,&a,2,0);
    assert(capture(t,0,1,0,out));
    assert(out[3].events[0].prev==c.id && !strcmp(out[3].names[c.id % STALL_NAMES].text,"holder"));
    pthread_t threads[2];
    running=1;
    for (unsigned i=0;i<2;i++) assert(!pthread_create(&threads[i],NULL,writer,(void *)(uintptr_t)i));
    for (unsigned i=0;i<200;i++) {
        assert(capture(t,1,0,0,NULL));
        assert(capture(t,0,1,0,out));
        for (unsigned j=0;j<2;j++)
            for (unsigned k=0;k<out[j].written && k<STALL_ENTRIES;k++)
                assert(out[j].events[k].event==STALL_IDLE && out[j].events[k].source==j);
    }
    __atomic_store_n(&running,0,__ATOMIC_RELEASE);
    for (unsigned i=0;i<2;i++) assert(!pthread_join(threads[i],NULL));
}
'''
with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    (tmp / "test.c").write_text(fixture)
    (tmp / "aros").mkdir()
    (tmp / "aros/stalltrace.h").write_bytes((root / "compiler/include/aros/stalltrace.h").read_bytes())
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-pthread", "-I", str(tmp),
                    "-I", str(root / "arch/aarch64-native/kernel"), "test.c", "-o", "test"],
                   cwd=tmp, check=True)
    capture = tmp / "capture"
    capture.write_bytes(subprocess.check_output([tmp / "test"], timeout=20))
    names, events, stats, bins = parse(capture)
    assert names[7] == "wake.ping" and events == [(23, 1, "run", 7, -5, 2, 4, 0, 10, 0, 0, 0)]
    assert percentile(bins[1], 99) == "8..15" and stats[1]["matched"] == 2
    output = tmp / "trace.json"
    subprocess.run([sys.executable, here / "analyze.py", capture, "--perfetto", output], check=True)
    interval = json.loads(output.read_text())["traceEvents"][-1]
    assert interval["ts"] == 13 and interval["dur"] == 10 and interval["tid"] == 7
    capture.write_text(capture.read_text().split("StallTrace end")[0])
    try:
        parse(capture)
    except ValueError:
        pass
    else:
        raise AssertionError("truncated capture accepted")
print("StallTrace host PASS")
