#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Summarize C:StallTrace output and optionally export a Perfetto timeline."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path

VERSION = 3
PREV, IDLED, MATCH = 8, 16, 4


def parse(path, pending=False):
    """The capture; with pending=True also the waits it lists, as
    (woken_us, task, priority, waking_cpu, offered_cpu, mask, age_us)."""
    names, events, stats, waits = {}, [], {}, []
    bins = defaultdict(Counter)
    started = ended = False
    for line in path.read_text(encoding="latin1").splitlines():
        if line.startswith(f"StallTrace v{VERSION} unit=us "):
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
            elif line.startswith("pending "):
                continue
            elif line.startswith("wait "):
                us, task, pri, cpu, offered, mask, age = line.split()[1:]
                waits.append((int(us), int(task), int(pri), int(cpu), int(offered), int(mask, 16), int(age)))
            elif line.startswith("event "):
                _, us, cpu, kind, *fields = line.split()
                if len(fields) != 9:
                    raise ValueError("unexpected event: " + line)
                events.append((int(us), int(cpu), kind) + tuple(int(f) for f in fields))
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
    waits.sort(key=lambda w: w[0])
    return (names, events, stats, bins, waits) if pending else (names, events, stats, bins)


def holder(names, flags, prev, prev_pri, prev_us):
    """What the CPU did since its previous decision, as text."""
    if not flags & PREV:
        return "unknown"
    if flags & IDLED:
        return f"idle {prev_us} us"
    return f"{prev} {names.get(prev, '')} pri {prev_pri} ran {prev_us} us".replace("  ", " ")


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
    names, events, stats, bins, waits = parse(args.capture, pending=True)
    if waits:
        print("Woken and not yet run: age us, task, priority, woken on CPU, offered to, mask")
        for us, task, pri, cpu, offered, mask, age in sorted(waits, key=lambda w: -w[6]):
            where = "nowhere" if offered == 255 else f"CPU {offered}"
            print(f"{age:9d}  {task} {names.get(task, '')}  pri {pri}  CPU {cpu}  offered {where}  mask 0x{mask:08x}")
    for cpu, row in sorted(stats.items()):
        print(f"CPU {cpu}  n={row['matched']}  p50={percentile(bins[cpu], 50)}  "
              f"p99={percentile(bins[cpu], 99)}  max={row['max_us']} us  "
              f"overwritten={row['overwritten']}  collisions={row['collisions']}  "
              f"backwards={row['backwards']}")
    trace, slow = [], []
    held = defaultdict(lambda: [0, 0, 0])
    for us, cpu, kind, task, pri, state, flags, source, delay, prev, prev_pri, prev_us in events:
        name = f"{task} {names.get(task, '')}".strip()
        before = holder(names, flags, prev, prev_pri, prev_us)
        if kind == "offer":
            name = f"{name} to CPU {source}"
        trace.append(dict(ph="i", s="t", ts=us, pid=1, tid=cpu, name=f"{kind} {name}",
                          args=dict(priority=pri, state=state, flags=flags, before=before)))
        if kind == "run" and flags & MATCH:
            slow.append((delay, us, source, cpu, name, before))
            # Separate tracks for different tasks, including cross-CPU wakes.
            trace.append(dict(ph="X", ts=us-delay, dur=delay, pid=2, tid=task,
                              name=f"ready {name}", args=dict(source=source, cpu=cpu)))
            if flags & PREV:
                key = "idle" if flags & IDLED else f"{prev} {names.get(prev, '')}".strip()
                row = held[key]
                row[0] += 1
                row[1] += delay
                row[2] = max(row[2], prev_us)
    if slow:
        print("Longest retained ready-to-run delays, and what the CPU did before")
        for delay, us, source, cpu, name, before in sorted(slow, reverse=True)[:12]:
            print(f"{delay:9d} us  CPU {source}->{cpu}  at {us}  {name}  after {before}")
    if held:
        print("Before retained dispatches: runs, summed delay us, longest stretch us")
        for key, (count, total, longest) in sorted(held.items(), key=lambda kv: -kv[1][1])[:12]:
            print(f"{count:6d} {total:10d} {longest:10d}  {key}")
    for us, task, pri, cpu, offered, mask, age in waits:
        # A wait still open at the capture's end, on the task's track
        trace.append(dict(ph="X", ts=us, dur=age, pid=2, tid=task,
                          name=f"pending {task} {names.get(task, '')}".strip(),
                          args=dict(cpu=cpu, offered=offered, mask=f"0x{mask:08x}", priority=pri)))
    if args.perfetto:
        if not events and not waits:
            parser.error("no retained events to export")
        args.perfetto.write_text(json.dumps({"traceEvents": trace}) + "\n")


if __name__ == "__main__":
    main()
