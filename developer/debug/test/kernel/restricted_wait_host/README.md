<!-- Copyright (C) 2026 John KNIPPER <code@jkn.me> -->
<!-- Licensed under the AROS Public License (APL) Version 1.1. -->

# Restricted wait scheduler fixture

Run `python3 run.py --out /absolute/fresh/path/outside/source`.
The runner compiles the Apple scheduler unit as it is built: the platform's
`CORE_SCHEDULER_PARK` and `CORE_SCHEDULER_RESUME_CPU` hooks, the SMP part of
the native scheduler it includes (`core_Schedule`, `core_Switch`,
`core_Dispatch`, `core_EnqueueWoken`, `core_ReschedTask`, freeze and thaw),
`restricted_park`, `restricted_park_control` and the controller queries. It
adds the wait, wake, cancel, timed-wait and suspension helpers of
`restricted.c` and its scalar INFO/WAIT/WAIT_FOR/WAKE cases. Task flags and
states, `IETF_*` and the park reasons are taken from their headers.

The host models four CPUs, each with its running task, scheduling flags and
IRQ mask, the four run lists with their sentinels, and `krnIPIPost`. A lock
is taken only with IRQ and FIQ masked and only after the locks of lower rank
(TaskRunning, TaskReady, TaskWait, TaskSpinning); a list is changed only by a
holder of its lock; an IPI is posted with no list lock held; between two
operations every task's state names the list it is on. Any breach fails an
assertion. A switch saves the frame before `core_Switch()`; an
`IPI_SCHEDULE` on an idle CPU dispatches, on a busy one it expires the
quantum and asks `core_Schedule()`.

The baseline exercises wake before the context save completes, wake after
parking, repeated wake, parking at the switch while the CPU then runs a task
of higher priority, a native wake followed by re-parking at dispatch, wrong
context/domain/channel, a wait admitted by another task, a removed task,
ordinary native tasks and their own `Wait()` park, freeze ownership and a
remembered wake on thaw, a thread frozen while it parks, stale and exhausted
wake generations and domain-close wakeup. An un-parked thread is inserted
after the higher-priority ready tasks and before those of its priority, and
carries `IETF_WOKEN` until it is dispatched. The kick goes to an idle CPU the
thread may run on (its resume CPU when its context names one); with none,
the current CPU asks for a switch and no IPI is sent.

Timed waits use the actual admission, deadline, expiry and one-shot delivery
helpers with a synthetic monotonic clock. Tests cover zero/overflow, duplicate
admission, early/deadline expiry, wake before/at deadline, expiry before save,
expiry while suspended, late wake, close and retained timer accounting.
Counted suspension covers running (IPI to the owning CPU, parked by its
scheduler), ready (parked at once) and waiting threads, resume before the
IPI is taken, nested counts, wake while suspended, resume while waiting,
count overflow, a thread inside its own handler, close cancellation and
external freeze ownership. The controller state query distinguishes admitted
waits from contexts actually on the wait list; a thread made ready by a
native wake is not reported parked.

The fixture disables tracing and models CPU capacities. An idle CPU with
higher capacity wins within the eligible set. Ties prefer the previous
CPU. An eligible higher-priority wake stays local. A native wake and the
subsequent release of a parked thread deliver one scheduling IPI each.

Thirty-four separately compiled mutations must fail their intended
assertions under ASan/UBSan. Twenty are in the restricted helpers and park
control (timers, generations, suspension, ownership, the park acknowledgement,
the remote preemption request). Three drop the park hook from
`core_Schedule()`, `core_Switch()` or `core_Dispatch()`. Eleven cover CPU capacity, the previous CPU, the
woken marker, tail insertion, a kick to a busy CPU or one outside the
affinity, no kick, no local switch request, the TaskReady/TaskWait lock
order, a wait list change without its lock and park control with interrupts
unmasked.

This is deterministic interleaving coverage, not concurrent SMP execution.
It does not qualify hardware register save/restore, real IPIs, lock
fairness, exception return, timer interrupt entry, hardware clock reads or
task retirement. A coherent guest workload must prove two-CPU peer and
controller wake, cancellation and suspension while parked, simultaneous
wake/expiry, progress while native tasks idle and full retained-state drain
on close.

## Apple SMP placement experiment

The host fixture exercises the three runtime policies using the same two
switch-outs. It checks a successful handoff, an idle CPU losing the race,
priority, affinity, saved contexts, wake ordering, exceptions, suspension,
CPU availability, stale samples, ID collisions, policy changes and timing
boundaries. It models list ownership and IPIs. It cannot measure M1 latency.

Build the standalone command with the native AROS_BUILD and AROS_CROSSTOOLS
environment variables set. Run `./build-placement /new/path/Placement`.
The kernel and command need the same placement.h. The kernel defaults to
`off` at boot. Run `Placement` without arguments for a snapshot. Use a single
controller and return to `Placement off` even if a measurement fails.

| Command | Effect |
| --- | --- |
| `Placement off` | Keep normal dispatch order and stop sampling. |
| `Placement observe` | Count opportunities while keeping dispatch order. |
| `Placement pair` | Also offer a long-running head to an eligible idle CPU of higher nominal capacity and run its short peer locally. |

A sample measures elapsed microseconds since dispatch, including interrupts.
A long interval is at least 1000 us, a short one below 500 us. Only the two
first ready tasks at equal priority qualify and both samples must be at most
16 ms old. These are experimental cutoffs. The 256 slots hold IDs and timing
hints only. Collisions discard hints. An offer changes order once per sample
and never binds or reserves a CPU. A target that becomes busy may miss it.

Take two snapshots without changing policy between them. Compare deltas
within one boot and epoch. Counters are cumulative and sampled independently.
An offer counts as landed only when the original head is dispatched on the
target. Another CPU counts as missed. Eviction, cancellation, policy changes
and pending work can leave offers unmatched. A mode change invalidates prior
hints, but an in-flight dispatch can finish. Allow a warm-up before sampling.

On one stable image, start at a fixed frequency with ScaleBench and a
Chromium scroll alone. Compare off, observe and pair in rotating order with
repeated runs. Check candidates before interpreting a null result. Repeat
with Zed and Ferail separately and together only after the graphics lock
issue has cleared. Keep startup timing, page, viewport and cache state
comparable. Save callback intervals, wake delays, throughput, temperature,
crash logs and close/reopen outcomes. Reject gains that regress responsiveness
or correctness. The rated capacity is a hint and may not predict throughput
at the chosen frequency.

## Changes to a running task's CPU mask

The fixture also runs the two task.resource affinity setters and Apple's
reschedule adapter. A running task whose owner is excluded must first leave
that CPU, even if the ready list is empty. The owner saves the context,
publishes the task and offers it to an eligible idle CPU. The model delivers
each IPI explicitly, including the case where a task changes its own mask.
It covers local replacements, widening the mask before the interrupt,
temporary saved-context pinning, parked tasks and masks with offline holes.
A mask covering only a halted CPU must fail for both tasks and their children.
The fixture simulates interrupts and CPU availability. On hardware also run
the migration and concurrent mask changes in developer/debug/test/smp/smpaffinity.c.

## Large native executable mappings on Apple SMP

Keep both scheduling policies off. Record the initial mode with
`Placement rx` before changing it. The current kernel starts in `publish`.
Earlier RX2 images started in `pace` or `off`. On one boot compare one candidate at
a time to `Placement rx off`. Restore the recorded mode after the series.
Use `Placement rx off` to revert to per-page publication if needed.
Only read/execute requests for at least 1 MiB wholly inside the code window
qualify. Each call samples the policy once and retains the normal descriptor,
cache and alias checks. Each leaf still uses break-before-make. Invalidation
of a single VA reaches all ASIDs and peers. Splitting a block always falls
back to full invalidation.

| Placement rx | Pages per rendezvous | TLB invalidation | Peer interval |
|---|---:|---|---|
| off | 1 | full | none |
| batch | 16 | full | none |
| leaf | 1 | single VA | none |
| burst | 16 | single VA | none |
| gap | 16 | full | 12 µs |
| pace | 16 | single VA | 12 µs |
| publish | none | full, twice per program | none |

`publish` changes the permission bits of live leaves in place: read-only and
not executable, cache maintenance, then executable. No page is without a
translation, so no processor is stopped. A range with a page in another state
(a guard, a hole, code that already runs) is done as in `pace`.

In `gap` and `pace` the publisher briefly waits between groups with the
lock released. It skips the interval for masked interrupts, Disable, Forbid
and missing task context. RX3 counts intervals reaching the deadline as
`gaps`. Reject a paced run with no gaps. The private control version changed
so build Placement from the matching sources.

Read `Placement rx` before launch and after settling. Compare deltas at
the same epoch. The independent cumulative counters cover all qualifying
callers, including Chromium and helper processes. Successful ranges count
pages, completed rendezvous and elapsed microseconds including preemption.
Elapsed time is wall time in the protection loop. Compare actual animation
gaps separately. Discard a run on any failure increment, online mask change,
timeout, crash, failed close or unexpected policy. Check the kernel log for
long individual stops. A switch cannot cancel an in-flight call.

Run `python3 ../restricted_alias_host/rxbatch.py` from this directory.
It checks all seven modes with the native protection loop and the AArch64 page
table walker on host memory. The host spies verify calls to cache and TLB
operations. Actual CPU stop duration and coherence need target testing.
