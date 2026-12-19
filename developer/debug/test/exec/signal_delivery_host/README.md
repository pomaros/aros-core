# Remote signal delivery

Run `python3 run.py --output NEW_DIRECTORY` from this directory, or invoke
the script by its full path. Python 3 and Clang are required.

The fixture compiles the actual `Signal`, `signal_Forward` and `signal_hook`
from `rom/exec/signal.c` with ASan/UBSan. The sender is on CPU 0 and the
target may only run on CPU 1, so every live signal is forwarded. The call
queue defers the forwarded call until the test drains it, and runs it with
CPU 1 as the current CPU.

It checks that the bits are in the task before `Signal()` returns, that a
signal whose bits are all pending already sends nothing, that a delayed call
does not bring back bits the task cleared and waits on again, that the call
on the owning CPU wakes a waiting task (`krnSysCallReschedTask`) and asks for
preemption when the task outranks the running one, that exception bits raise
`TF_EXCEPT` on the owning CPU, and that a terminal task records its bits
with no call sent after it.

Four compiling mutants must fail their intended assertion: publishing the
bits only on the path that does not forward, a forwarded call that carries
the bits it saw, forwarding although every bit was pending, and forwarding
to a terminal task.

The Exec locks and the IPI backend are deterministic host stubs. This is not
an inter-CPU race, real interrupt, queue-exhaustion or guest scheduling proof.
