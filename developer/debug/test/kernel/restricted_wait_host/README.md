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
