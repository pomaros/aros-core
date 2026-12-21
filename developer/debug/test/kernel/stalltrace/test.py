#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Exercise the actual recorder, capture protocol and text report on the host."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from analyze import parse, percentile

here = Path(__file__).resolve().parent
root = here.parents[4]
command = (root / "workbench/c/StallTrace.c").read_text()
control = command[command.index("static BOOL capture("):command.index("/* The trace's clock")]
waits = command[command.index("/* The trace's clock"):command.index("/* Names of live tasks")]
report = command[command.index("static void pending_report("):command.index("#define CALLS")]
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
typedef uintptr_t IPTR;
struct Task { unsigned id; struct { int ln_Pri; const char *ln_Name; } tc_Node; IPTR iet_CpuAffinity; };
#define TASKAFFINITY_ANY ((IPTR)-1)
#define TASKAFFINITY_ALL_BUT_SELF ((IPTR)-2)
#define GetIntETask(t) (t)
static inline BOOL core_AffinityMatch(struct Task *t, uint32_t m)
{ return t->iet_CpuAffinity == TASKAFFINITY_ANY || (t->iet_CpuAffinity && t->iet_CpuAffinity != TASKAFFINITY_ALL_BUT_SELF && (((uint32_t *)t->iet_CpuAffinity)[0] & m)); }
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

''' + control + waits + r'''
static void pending_names(const struct Pending *p, unsigned count) { (void)p; (void)count; }
''' + report + r'''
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
    static uint32_t two = 0x6;
    struct Task a = {7, {-5, "wake.ping"}, TASKAFFINITY_ANY}, b = {7 + STALL_PENDING, {1, "other"}, TASKAFFINITY_ANY},
        c = {9, {3, "holder"}, TASKAFFINITY_ANY}, d = {11, {2, "pinned"}, (IPTR)&two};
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
    report(out,0,NULL,0,0);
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
    /* Pending wakes: a task woken and not yet run, with its mask, priority
       and the CPU it was offered to, read live; a dispatch takes it off */
    static struct Pending seen[STALL_PENDING];
    uint64_t now;
    assert(capture(t,1,0,0,NULL));
    core=0; stamp=400; core_Trace(STALL_WAKE,&d,3,2);
    assert(t->pending[d.id].task==d.id && t->pending[d.id].mask==0x6 && t->pending[d.id].priority==2);
    assert(t->pending[d.id].cpu==0 && t->pending[d.id].offered==STALL_NO_CPU);
    core_Trace(STALL_OFFER,&d,2,0);
    assert(t->pending[d.id].offered==2);
    core=1; stamp=405; core_Trace(STALL_WAKE,&a,3,2);
    assert(t->pending[a.id].offered==1 && t->pending[a.id].mask==UINT32_MAX);
    assert(pending(t,0,seen,&now)==2 && now==0);
    report(NULL,FALSE,seen,2,now);
    core=2; stamp=430; core_Trace(STALL_RUN,&d,2,0);
    assert(pending(t,0,seen,&now)==1 && seen[0].w.task==a.id);
    /* What a debugger reads from a stopped system, for decode.py */
    FILE *dump = fopen("dump.bin", "wb");
    assert(dump && fwrite(t, sizeof(*t), 1, dump) == 1 && !fclose(dump));
    assert(capture(t,0,1,0,out));
    assert(out[0].events[1].event==STALL_OFFER && out[0].events[1].source==2);
    assert(out[2].events[0].delay==30 && out[2].events[0].source==0);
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
    output = subprocess.check_output([tmp / "test"], cwd=tmp, timeout=20).decode("latin1")
    # A raw dump of the live trace, decoded by the command's own report code
    size = subprocess.check_output([sys.executable, here / "decode.py", "--size"], text=True)
    assert int(size) == (tmp / "dump.bin").stat().st_size, size
    decoded = subprocess.check_output([sys.executable, here / "decode.py", tmp / "dump.bin"], text=True)
    assert decoded.startswith("decoded state=2 minimum_us=0 clock=0\nStallTrace v3 "), decoded
    assert "wait 405 7 -5 1 1 0xffffffff 25\n" in decoded, decoded
    (tmp / "decoded").write_text(decoded)
    _, dumped, _, _, dumped_waits = parse(tmp / "decoded", pending=True)
    assert dumped_waits == [(405, 7, -5, 1, 1, 0xffffffff, 25)], dumped_waits
    assert (430, 2, "run", 11, 2, 2, 4, 0, 30, 0, 0, 0) in dumped, dumped
    later = subprocess.check_output([sys.executable, here / "decode.py", tmp / "dump.bin", "--now", "1405"], text=True)
    assert "wait 405 7 -5 1 1 0xffffffff 1000\n" in later, later
    (tmp / "short.bin").write_bytes(b"\0" * 16)
    assert subprocess.run([sys.executable, here / "decode.py", tmp / "short.bin"],
                          capture_output=True).returncode == 2
    first, waiting = output.split("StallTrace end\n")[:2]
    capture.write_text(first + "StallTrace end\n")
    names, events, stats, bins = parse(capture)
    capture.write_text(waiting + "StallTrace end\n")
    _, _, _, _, waits = parse(capture, pending=True)
    assert waits == [(400, 11, 2, 0, 2, 0x6, 0), (405, 7, -5, 1, 1, 0xffffffff, 0)], waits
    pending_trace = tmp / "pending.json"
    subprocess.run([sys.executable, here / "analyze.py", capture, "--perfetto", pending_trace], check=True)
    open_waits = [e for e in json.loads(pending_trace.read_text())["traceEvents"] if e["name"].startswith("pending")]
    assert [e["tid"] for e in open_waits] == [11, 7] and open_waits[0]["args"]["offered"] == 2
    capture.write_text(first + "StallTrace end\n")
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
    # A GUI pipeline timeline merged with the capture: one key press drawn
    # by the GPU, then a mark the dying writer cut short.
    capture.write_text(first + "StallTrace end\n")
    timeline = tmp / "gui.txt"
    timeline.write_text("gpui-timeline 1 clock=1 task=7 capacity=32768\nlost 0 2\n"
                        "5 park 33\n20 wake 16\n15 input 7\n21 dispatch_begin 7\n23 dispatch_end 7\n"
                        "23 tick 2\n24 frame_begin 0\n30 draw_begin 0\n31 acquired 1\n40 submitted 1\n"
                        "41 present_begin 1\n42 draw_end 0\n43 frame_end 0\n60 gpu_done 1\n70 par")
    merged = tmp / "merged.json"
    report = subprocess.check_output([sys.executable, here / "analyze.py", capture, "--gui", timeline,
                                      "--perfetto", merged], text=True)
    assert "GUI task 7: 14 marks, 2 lost" in report, report
    assert "rawkey     n=1  p50=26  p90=26  p99=26  max=26" in report, report
    assert "       26  rawkey     at 15  5 6 9 15 25 26 45" in report, report
    events = json.loads(merged.read_text())["traceEvents"]
    assert [e["args"] for e in events if e.get("name") == "tick"] == [dict(skipped=2)], events
    gui = [e for e in events if e.get("pid") == 3 and e["ph"] == "X"]
    assert sorted((e["name"], e["tid"], e["ts"], e["dur"]) for e in gui) == [
        ("dispatch rawkey", 7, 21, 2), ("draw", 7, 30, 12), ("frame", 7, 24, 19),
        ("frame 1", 0, 40, 20), ("parked", 7, 5, 15)], gui
    alone = subprocess.check_output([sys.executable, here / "analyze.py", "--gui", timeline], text=True)
    assert alone == report.split("CPU ")[0], alone
    # The same marks as the ring lies in memory: capacity 16, written 15,
    # one torn mark (sequence not yet stored)
    stages = {n: i + 1 for i, n in enumerate(("park", "wake", "input", "dispatch_begin", "dispatch_end",
              "frame_begin", "frame_end", "draw_begin", "draw_end", "acquired", "submitted", "gpu_done",
              "present_begin", "present_end", "tick"))}
    marks = [line.split() for line in timeline.read_text().splitlines()[2:-1]]
    ring = bytearray(b"GPUITL01" + struct.pack("<6IQ", 1, 1, 7, 16, 24, 0, len(marks) + 2) + bytes(16 * 24))
    for index, (us, stage, arg) in enumerate(marks + [["80", "park", "1"], ["90", "wake", "0"]]):
        struct.pack_into("<QQII", ring, 40 + index * 24, 0 if index == 14 else index + 1, int(us),
                         stages[stage], int(arg))
    (tmp / "ring.bin").write_bytes(ring)
    from_ring = subprocess.check_output([sys.executable, here / "analyze.py", "--gui-ring", tmp / "ring.bin"],
                                        text=True)
    assert from_ring.startswith("GUI task 7: 15 marks, 1 lost\n"), from_ring
    assert "rawkey     n=1  p50=26" in from_ring, from_ring
print("StallTrace host PASS")
