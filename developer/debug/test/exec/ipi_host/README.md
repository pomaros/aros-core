# IPI call queue host regression

Run from any directory with Python 3 and Clang:

```sh
python3 developer/debug/test/exec/ipi_host/run.py
```

`--core PATH` selects another source checkout; `--cc PATH` selects the host
compiler. On every run the script takes the shared call queues
(`rom/kernel/kernel_ipicall.c`) as they are, and the Apple port's interrupt
mask functions (`kernel_ipiport.h`), its serve predicate `krnIPIPortCanServe`
and its `krnIPIPortServe` (`kernel_ipi.c`), with each DAIF access replaced
by a simulated CPU's mask word.

Two CPUs are simulated in one thread. For every IRQ/FIQ mask combination the
harness checks that the masks come back exactly as they were, that a CPU
with either mask set (or inside Disable()) is told to serve its own calls,
that serving runs the calls with both masks set and one more Disable() level
and then restores the caller's masks, that a sender whose pool is empty runs
its own queued call before it waits only when it cannot take its interrupt,
and that a synchronous call returns once the target has run it, with calls
run in the order they were sent. Targets past the last CPU and too many
arguments send nothing. A call in two steps (`krnIPICallReserve`,
`krnIPICallCommit`, `krnIPICallUnreserve`) is checked too: with the pool empty
the reserve returns NULL at once, without a pause and without running the
sender's own calls; an entry given back can be reserved again; a committed call
runs on its target and its entry comes back. Everything runs under ASan/UBSan.

Seven negative controls must fail their intended assertion: a restore that
loses the IRQ mask, the native FIQ-only predicate in place of Apple's IRQ/FIQ
one, a sender that waits on an empty pool without serving, serving without
the Disable() level, a reserve that waits, an unreserve that loses the entry,
and a commit that sends nothing.

These are deterministic host contracts. They do not execute AArch64 privileged
instructions, the idle-poll kick, real interrupts, inter-CPU races or guest
scheduling. Target compilation and bounded VM/native SMP qualification remain
necessary. The native port's `kernel_ipiport.h` and `kernel_ipi.c` are not
covered here.
