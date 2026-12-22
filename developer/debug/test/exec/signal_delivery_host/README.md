# Remote signal delivery

Run `python3 run.py --output NEW_DIRECTORY` from this directory, or invoke
the script by its full path. Python 3 and Clang are required.

The fixture compiles the actual `Signal`, `signal_Forward` and `signal_hook`
from `rom/exec/signal.c` with ASan/UBSan. The sender is on CPU 0 and the
target may only run on CPU 1, so remote forwarding can be observed. The call
queue defers the forwarded call until the test drains it, and runs it with
CPU 1 as the current CPU.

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

Ten compiling mutants must fail their intended assertion. They cover publishing the
bits only on the path that does not forward, a forwarded call that carries
the bits it saw, forwarding although every ordinary bit was pending,
skipping an already pending exception, forwarding to a
terminal task, waking a task of the running task's priority without asking
the scheduler, interrupting a running task that is not about to wait, and
sending nothing to a task that is about to wait or that has exception bits
pending, and asking a halted CPU.

The Exec locks and the IPI backend are deterministic host stubs. This is not
an inter-CPU race, real interrupt, queue-exhaustion or guest scheduling proof.
