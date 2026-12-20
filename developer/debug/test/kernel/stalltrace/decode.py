#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Turn a raw memory dump of the kernel's StallTrace into C:StallTrace text.

A debugger reads `bytes` bytes at `trace` (both printed on the debug console
by StallTrace START and WATCH) from a stopped system. The capture's logs and
its pending wakes are printed by the command's own report code, compiled for
this host, in the format analyze.py reads. The dump has no clock reading: a
wait's age is measured from --now, by default the newest event in the dump.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
root = here.parents[4]


def program():
    command = (root / "workbench/c/StallTrace.c").read_text(encoding="latin1")
    report = command[command.index("static void pending_report("):command.index("#define CALLS")]
    return r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#include "aros/stalltrace.h"
struct Pending { struct StallWake w; uint64_t age; };
static void pending_names(const struct Pending *p, unsigned count) { (void)p; (void)count; }
''' + report + r'''
static int older(const void *a, const void *b)
{
    const struct Pending *x = a, *y = b;
    return x->w.us < y->w.us ? -1 : x->w.us > y->w.us;
}

int main(int argc, char **argv)
{
    static struct StallTrace t;
    static struct StallLog logs[STALL_CPUS];
    static struct Pending waits[STALL_PENDING];
    unsigned count = 0;
    uint64_t now = argc > 2 ? strtoull(argv[2], NULL, 0) : 0;
    FILE *f = fopen(argv[1], "rb");
    long size;
    if (argc == 2 && !strcmp(argv[1], "--size")) {
        printf("%zu\n", sizeof(t));
        return 0;
    }
    if (!f || fseek(f, 0, SEEK_END) || (size = ftell(f)) != (long)sizeof(t) ||
        fseek(f, 0, SEEK_SET) || fread(&t, sizeof(t), 1, f) != 1) {
        fprintf(stderr, "decode: need a dump of exactly %zu bytes\n", sizeof(t));
        return 2;
    }
    if (t.state > STALL_ON || t.clock > STALL_CLOCK_CNTVCT_US) {
        fprintf(stderr, "decode: not a StallTrace v%u dump (state %u clock %u)\n",
            STALL_VERSION, t.state, t.clock);
        return 2;
    }
    for (unsigned cpu = 0; cpu < STALL_CPUS; ++cpu) {
        const struct StallLog *log = &t.cpu[cpu].log;
        logs[cpu] = *log;
        for (uint64_t j = log->written > STALL_ENTRIES ? log->written - STALL_ENTRIES : 0;
             !argv[2] && j < log->written; ++j)
            if (log->events[j % STALL_ENTRIES].us > now)
                now = log->events[j % STALL_ENTRIES].us;
    }
    for (unsigned i = 0; i < STALL_PENDING; ++i)
        if (t.pending[i].task) {
            waits[count].w = t.pending[i];
            waits[count].age = now > t.pending[i].us ? now - t.pending[i].us : 0;
            ++count;
        }
    qsort(waits, count, sizeof(waits[0]), older);
    printf("decoded state=%u minimum_us=%u clock=%u\n", t.state, t.minimum, t.clock);
    report(logs, FALSE, waits, count, now);
    return 0;
}
'''


def build(work):
    work = Path(work)
    (work / "aros").mkdir()
    (work / "aros/stalltrace.h").write_bytes((root / "compiler/include/aros/stalltrace.h").read_bytes())
    (work / "decode.c").write_text(program())
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(work),
                    "decode.c", "-o", "decode"], cwd=work, check=True)
    return work / "decode"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dump", type=Path, nargs="?")
    parser.add_argument("--now", type=int, help="the trace clock at the stop, in us")
    parser.add_argument("--size", action="store_true", help="print the dump size and exit")
    args = parser.parse_args()
    if not args.size and not args.dump:
        parser.error("give a dump or --size")
    with tempfile.TemporaryDirectory() as work:
        decoder = build(work)
        command = [decoder, "--size"] if args.size else [decoder, args.dump] + (
            [str(args.now)] if args.now is not None else [])
        sys.exit(subprocess.run(command).returncode)


if __name__ == "__main__":
    main()
