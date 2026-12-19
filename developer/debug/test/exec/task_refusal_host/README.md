# Task refusal record, host test

`run.py --output DIR` compiles the production helpers of `rom/exec/refusal.h`
and the production text of `rom/task/DescribeTaskRefusal.c` on the host and
checks:

- a task without an ETask takes no record;
- retries of the same request fold into one refusal that keeps the first size;
- the record keeps the newest four refusals and returns them oldest first;
- reading with `TRRF_CLEAR` empties it;
- the sentence written for each kind, and a cut text is terminated.

Six variants of the production text, one per rule, must fail. The memory
attribute bits are read from `compiler/include/exec/memory.h`.

The behaviour in a running system is checked in the QEMU guest: see
`upstream-sync-kit/bench/launch-diag/`.
