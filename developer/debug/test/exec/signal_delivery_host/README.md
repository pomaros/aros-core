# Remote signal delivery

Run `python3 run.py --output NEW_DIRECTORY` from this directory, or invoke
the script by its full path. Python 3 and Clang are required.

The fixture compiles the actual `Signal`, `signal_Forward` and `signal_hook`
from `rom/exec/signal.c` with ASan/UBSan. The sender is on CPU 0 and the
first target may only run on CPU 1, so remote forwarding can be observed. The call
queue defers the forwarded call until the test drains it, and runs it with
the selected CPU as the current CPU.

It checks that the bits are in the task before `Signal()` returns, that a
task running on another CPU outside `Wait()` has no call sent to it while one
that is in `Wait()` (`iet_WaitArmed`) or has exception bits pending has, that a
signal whose bits are all pending already sends nothing unless one has
become an exception, that a delayed call
does not bring back bits the task cleared and waits on again, that the call
on the owning CPU wakes a waiting task (`krnSysCallReschedTask`) and asks for
preemption when the task outranks the running one and for the scheduler to
decide when it has the running task's priority, that exception bits raise
`TF_EXCEPT` on the owning CPU, and that a terminal task records its bits
with no call sent after it, and that a CPU that has halted is passed over.
It also checks that the task is noted (`Exec_WakeBegin`) at every point where
`Signal()` still uses it, that the note is gone afterwards, and that the
removal of a task (`Exec_WaitWakers`) waits for neither a halted CPU nor a
note left by a crash.

The first twelve compiling mutants must fail their intended assertion. They cover publishing the
bits only on the path that does not forward, a forwarded call that carries
the bits it saw, forwarding although every ordinary bit was pending,
skipping an already pending exception, forwarding to a
terminal task, waking a task of the running task's priority without asking
the scheduler, interrupting a running task that is not about to wait, and
sending nothing to a task that is about to wait or that has exception bits
pending, asking a halted CPU, and waking a task without the note or without
taking it back.

The Exec locks and the IPI backend are deterministic host stubs. This is not
an inter-CPU race, real interrupt, queue-exhaustion or guest scheduling proof.

## Apple remote wake routing

The same fixture also builds the generic path without the routing hook.
With the hook it exercises the kernel selector on eight modeled CPUs,
including 400 waits on a four-CPU affinity interleaved with another mask.
Four additional mutants change observation, locality, rotation and offline
filtering. Run the native experiment with a matching kernel and Exec
(private SMP table version 9). Use the Placement command built by
`../../kernel/restricted_wait_host/build-placement`.

Keep dispatch placement off while isolating wake routing. The two
selectors are independent. Compare these modes at fixed P7 on one boot.

| Command | Remote Signal callback for ordinary waiters |
| --- | --- |
| `Placement route off` | First eligible online CPU, counters stopped. Boot default. |
| `Placement route observe` | Same destination, count opportunities and choices. |
| `Placement route idle` | Prefer the previous CPU when idle, then an idle alternative. Fall back to the original destination. |
| `Placement route spread` | Rotate through idle eligible CPUs, or through eligible CPUs when all are busy. |

Read `Placement route` before and after each run. Keep the epoch unchanged
and require online=0xff on M1. Use deltas of cpuN=first/chosen. The first
count follows the original policy, the second is the proposed destination
before Exec rechecks affinity and online state. The snapshots are cumulative
and each field is read independently. busy_to_idle counts opportunities
when the original CPU was busy and another was idle. no_idle counts busy
sets of two or more cores. single counts constrained calls. Use StallTrace
to assess actual wake latency. A callback can be delayed or forwarded again
if the task moves. Running tasks, exceptions and TryProcessMessage keep
their existing paths. Restore both `Placement route off` and `Placement off`
after measurements.
