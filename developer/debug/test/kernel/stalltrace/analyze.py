#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Summarize C:StallTrace output and optionally export a Perfetto timeline."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path


def parse(path):
    names, events, stats = {}, [], {}
    bins = defaultdict(Counter)
    started = ended = False
    for line in path.read_text(encoding="latin1").splitlines():
        if line.startswith("StallTrace v1 unit=us "):
            if started:
                raise ValueError("use a single capture per file")
            started = True
        elif started and line == "StallTrace end":
            ended = True
        elif started and not ended:
            if line.startswith("name "):
                _, task, name = line.split(" ", 2)
                names[int(task)] = name
            elif line.startswith("cpu="):
                row = dict((k, int(v)) for k, v in (s.split("=") for s in line.split()))
                cpu = row.pop("cpu")
                if cpu in stats:
                    raise ValueError("duplicate CPU")
                stats[cpu] = row
            elif line.startswith("bin "):
                cpu, low, count = map(int, line.split()[1:])
                bins[cpu][low] += count
            elif line.startswith("event "):
                _, us, cpu, kind, task, pri, state, flags, source, delay = line.split()
                events.append((int(us), int(cpu), kind, int(task), int(pri),
                               int(state), int(flags), int(source), int(delay)))
            elif line.strip():
                raise ValueError("unexpected record: " + line)
    if not ended:
        raise ValueError("missing header or truncated capture")
    for cpu, row in stats.items():
        if sum(bins[cpu].values()) != row["matched"]:
            raise ValueError("inconsistent histogram")
    if set(bins) - set(stats) or any(e[1] not in stats for e in events):
        raise ValueError("missing CPU summary")
    events.sort(key=lambda e: e[0])  # stable for equal stamps on a CPU
    return names, events, stats, bins


def percentile(hist, pct):
    target = (sum(hist.values()) * pct + 99) // 100
    for low, count in sorted(hist.items()):
        target -= count
        if target <= 0:
            return f">={low}" if low == 1 << 30 else f"{low}..{max(0, 2 * low - 1)}"
    return "-"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--perfetto", type=Path)
    args = parser.parse_args()
    names, events, stats, bins = parse(args.capture)
    for cpu, row in sorted(stats.items()):
        print(f"CPU {cpu}  n={row['matched']}  p50={percentile(bins[cpu], 50)}  "
              f"p99={percentile(bins[cpu], 99)}  max={row['max_us']} us  "
              f"overwritten={row['overwritten']}  collisions={row['collisions']}  "
              f"backwards={row['backwards']}")
    trace, slow = [], []
    for us, cpu, kind, task, pri, state, flags, source, delay in events:
        name = f"{task} {names.get(task, '')}".strip()
        trace.append(dict(ph="i", s="t", ts=us, pid=1, tid=cpu, name=f"{kind} {name}",
                          args=dict(priority=pri, state=state, flags=flags)))
        if kind == "run" and flags & 4:
            slow.append((delay, us, source, cpu, name))
            # Separate tracks for different tasks, including cross-CPU wakes.
            trace.append(dict(ph="X", ts=us-delay, dur=delay, pid=2, tid=task,
                              name=f"ready {name}", args=dict(source=source, cpu=cpu)))
    if slow:
        print("Longest retained ready-to-run delays")
        for delay, us, source, cpu, name in sorted(slow, reverse=True)[:12]:
            print(f"{delay:9d} us  CPU {source}->{cpu}  at {us}  {name}")
    if args.perfetto:
        if not events:
            parser.error("no retained events to export")
        args.perfetto.write_text(json.dumps({"traceEvents": trace}) + "\n")


if __name__ == "__main__":
    main()
