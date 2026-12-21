#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Licensed under the AROS Public License (APL) Version 1.1.
"""Summarize C:StallTrace output and optionally export a Perfetto timeline,
merged with GUI pipeline timelines (gpui_aros GPUI_AROS_TIMELINE files)."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import struct

VERSIONS = (2, 3)  # version 3 adds pending waits and offer events
GUI_KINDS = {1: "close", 2: "newsize", 3: "refresh", 4: "mousemove", 5: "mousedown",
             6: "mouseup", 7: "rawkey", 8: "menupick", 9: "activate", 10: "moved"}
PREV, IDLED, MATCH = 8, 16, 4


def parse(path, pending=False):
    """The capture; with pending=True also the waits it lists, as
    (woken_us, task, priority, waking_cpu, offered_cpu, mask, age_us)."""
    names, events, stats, waits = {}, [], {}, []
    bins = defaultdict(Counter)
    started = ended = False
    for line in path.read_text(encoding="latin1").splitlines():
        if any(line.startswith(f"StallTrace v{v} unit=us ") for v in VERSIONS):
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


def parse_gui(path):
    """A GUI pipeline timeline: (task, clock, marks), marks as
    (us, stage, arg) in recording order, and the count of lost marks."""
    lines = path.read_text(encoding="latin1").splitlines()
    head = lines[0].split() if lines else []
    if head[:2] != ["gpui-timeline", "1"]:
        raise ValueError(f"{path}: not a GUI timeline")
    fields = dict(f.split("=", 1) for f in head[2:])
    marks, lost = [], 0
    for line in lines[1:]:
        parts = line.split()
        if parts[:1] == ["lost"]:
            lost += int(parts[2])
        elif parts[:1] == ["end"] or not parts:
            continue
        elif len(parts) == 3:
            marks.append((int(parts[0]), parts[1], int(parts[2])))
        else:
            # The writer may stop mid-line when the program dies.
            break
    return int(fields["task"]), int(fields["clock"]), marks, lost


GUI_STAGES = ("park", "wake", "input", "dispatch_begin", "dispatch_end", "frame_begin",
              "frame_end", "draw_begin", "draw_end", "acquired", "submitted", "gpu_done",
              "present_begin", "present_end", "tick")


def parse_gui_ring(path):
    """A raw memory dump of the timeline's ring (gpui_aros timeline.rs), as
    parse_gui returns a file: the ring keeps the marks a writer could not
    save when the system stopped."""
    data = path.read_bytes()
    if data[:8] != b"GPUITL01":
        raise ValueError(f"{path}: not a GUI timeline ring")
    fmt, clock, task, capacity, size, _, written = struct.unpack_from("<6IQ", data, 8)
    if fmt != 1 or size != 24 or len(data) < 40 + capacity * size:
        raise ValueError(f"{path}: format {fmt}, mark size {size}, {len(data)} bytes")
    marks, lost = [], 0
    for index in range(max(0, written - capacity), written):
        seq, us, stage, arg = struct.unpack_from("<QQII", data, 40 + (index % capacity) * size)
        if seq != index + 1 or not 1 <= stage <= len(GUI_STAGES):
            lost += 1  # being written or overwritten when the system stopped
            continue
        marks.append((us, GUI_STAGES[stage - 1], arg))
    return task, clock, marks, lost


def gui_latencies(marks):
    """For each input event, the pipeline stages up to the first frame
    presented after its dispatch: a list of dicts of stage -> us."""
    out, wake, pending = [], None, None
    open_chains = []
    for index, (us, stage, arg) in enumerate(marks):
        if stage == "wake":
            wake = us
        elif stage == "input":
            pending = dict(input=us, kind=GUI_KINDS.get(arg, str(arg)))
        elif stage == "dispatch_begin" and pending:
            pending["wake"] = wake if wake is not None and wake >= pending["input"] else None
            pending["dispatch"] = us
            open_chains.append(pending)
            out.append(pending)
            pending = None
        elif stage in ("frame_begin", "draw_begin", "submitted", "present_begin", "present_end", "gpu_done"):
            for chain in open_chains:
                if stage == "gpu_done":
                    if chain.get("frame_seq") == arg:
                        chain["gpu_done"] = us
                    continue
                if stage == "submitted":
                    chain.setdefault("submitted", us)
                    chain.setdefault("frame_seq", arg)
                    continue
                chain.setdefault(stage, us)
            if stage in ("present_begin", "present_end"):
                # Presented: the chains stay open only for their GPU completion
                open_chains = [c for c in open_chains if "frame_seq" in c and "gpu_done" not in c]
            elif stage == "gpu_done":
                open_chains = [c for c in open_chains if "gpu_done" not in c]
    return out


def gui_report(task, marks, lost):
    print(f"GUI task {task}: {len(marks)} marks, {lost} lost")
    chains = [c for c in gui_latencies(marks) if "present_begin" in c or "present_end" in c]
    if not chains:
        return
    for c in chains:
        c["presented"] = min(c.get("present_begin", 1 << 62), c.get("present_end", 1 << 62))
        c["total"] = c["presented"] - c["input"]
    # An input that changes nothing waits for the next frame drawn for
    # another reason: compare kinds separately.
    by_kind = defaultdict(list)
    for c in chains:
        by_kind[c["kind"]].append(c["total"])
    print("Input to the first frame presented after it, us")
    for kind, totals in sorted(by_kind.items()):
        totals.sort()
        pick = lambda pct: totals[min(len(totals) - 1, (len(totals) * pct) // 100)]
        print(f"  {kind:<9}  n={len(totals)}  p50={pick(50)}  p90={pick(90)}  p99={pick(99)}  max={totals[-1]}")
    print("Slowest: total us, kind, then us from the input to wake, dispatch, frame, draw, submit, present, GPU done")
    for c in sorted(chains, key=lambda c: -c["total"])[:12]:
        steps = " ".join("-" if c.get(k) is None else str(c[k] - c["input"])
                         for k in ("wake", "dispatch", "frame_begin", "draw_begin", "submitted",
                                   "presented", "gpu_done"))
        print(f"{c['total']:9d}  {c['kind']:<9}  at {c['input']}  {steps}")


def gui_trace(task, marks):
    """Perfetto events: process 3, the GUI task's pipeline on tid=task and
    the GPU's frames on tid 0."""
    trace = [dict(ph="M", name="process_name", pid=3, args=dict(name="GUI pipeline")),
             dict(ph="M", name="thread_name", pid=3, tid=task, args=dict(name=f"GUI task {task}")),
             dict(ph="M", name="thread_name", pid=3, tid=0, args=dict(name="GPU frames"))]
    begun, park, submitted = {}, None, {}
    for us, stage, arg in sorted(marks, key=lambda m: m[0]):
        base, _, edge = stage.rpartition("_")
        if edge == "begin":
            begun[base] = (us, arg)
        elif edge == "end" and base in begun:
            start, start_arg = begun.pop(base)
            name = base if base != "dispatch" else f"dispatch {GUI_KINDS.get(start_arg, start_arg)}"
            trace.append(dict(ph="X", ts=start, dur=us - start, pid=3, tid=task, name=name))
        elif stage == "park":
            park = (us, arg)
        elif stage == "wake" and park:
            trace.append(dict(ph="X", ts=park[0], dur=us - park[0], pid=3, tid=task, name="parked",
                              args=dict(timeout_ms=None if park[1] == 0xFFFFFFFF else park[1],
                                        signals=f"0x{arg:08x}")))
            park = None
        elif stage == "input":
            trace.append(dict(ph="i", s="t", ts=us, pid=3, tid=task,
                              name=f"input {GUI_KINDS.get(arg, arg)}"))
        elif stage == "tick":
            # A refresh tick of the frame clock; arg = refreshes skipped
            # before it because the frames ran late.
            trace.append(dict(ph="i", s="t", ts=us, pid=3, tid=task, name="tick",
                              args=dict(skipped=arg)))
        elif stage == "submitted":
            submitted[arg] = us
        elif stage == "gpu_done" and arg in submitted:
            start = submitted.pop(arg)
            trace.append(dict(ph="X", ts=start, dur=us - start, pid=3, tid=0, name=f"frame {arg}"))
        elif stage in ("acquired", "present_begin"):
            trace.append(dict(ph="i", s="t", ts=us, pid=3, tid=task, name=stage.replace("_begin", "")))
    return trace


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
    parser.add_argument("capture", type=Path, nargs="?")
    parser.add_argument("--perfetto", type=Path)
    parser.add_argument("--gui", type=Path, action="append", default=[],
                        help="a GUI pipeline timeline to report and merge")
    parser.add_argument("--gui-ring", type=Path, action="append", default=[],
                        help="a raw memory dump of a GUI timeline ring")
    args = parser.parse_args()
    if not args.capture and not args.gui and not args.gui_ring:
        parser.error("give a capture, a --gui timeline or both")
    gui = [parse_gui(path) for path in args.gui] + [parse_gui_ring(path) for path in args.gui_ring]
    extra = []
    for task, clock, marks, lost in gui:
        if args.capture and clock != 1:
            print(f"GUI task {task}: its clock is not the trace clock; times do not line up")
        gui_report(task, marks, lost)
        extra += gui_trace(task, marks)
    if not args.capture:
        if args.perfetto:
            args.perfetto.write_text(json.dumps({"traceEvents": extra}) + "\n")
        return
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
        if not events and not waits and not extra:
            parser.error("no retained events to export")
        args.perfetto.write_text(json.dumps({"traceEvents": trace + extra}) + "\n")


if __name__ == "__main__":
    main()
