# StallTrace

On native AArch64 SMP builds, C:StallTrace measures the time between
**leaving the wait list** and **being selected from the ready list**.
It uses the scheduler's microsecond clock. Both events run with the ready
list locked, including a restricted thread becoming runnable again.
The source CPU enqueued the task and the destination CPU selected it.
The source may have handled an interrupt on another task's behalf.

## Capture

Run these in the AROS Shell around the workload of interest.

```
StallTrace START MINUS 500
StallTrace STOP SUMMARY
StallTrace DUMP >RAM:slow.txt
```

MINUS means minimum microseconds. The example retains dispatches with a
measured delay of at least 500 us. All matched wakes count in the histogram.
Each retained dispatch also names what its CPU did just before: the task it
ran, with its priority and how long, or idle. When several tasks wait
together, the first one dispatched after the wait names the task that held
the CPU; the analyzer sums the delays by that holder.
For a timeline of individual decisions, omit MINUS.

```
StallTrace START
StallTrace STOP >RAM:timeline.txt
```

STOP closes the capture before printing. DUMP reads the stopped capture
again. START clears it. A second START while running or DUMP while running
is refused. Recording is off at boot. Display and file output happen after
releasing the recorder. Use a short window or a threshold for busy systems.

Copy the text file to the host. Run the analyzer in this directory.

```
python3 analyze.py timeline.txt --perfetto trace.json
```

Open trace.json in Perfetto. Process 1 has one track per CPU with scheduler
decisions. Process 2 has one track per task ID with ready-to-dispatch
intervals. A task may migrate. A zero duration is below the clock's
resolution. An idle event is a decision, not a measurement of idle time.

## Limits and interpretation

- Each CPU retains 256 events and up to 64 bounded task labels where the
  platform provides safe name reads. IDs identify tasks even when names
  collide, change or disappear. Names can include private information.
- Per-CPU counters cover the whole capture, including overwritten records.
  Wakes count at the source, matched delays at the destination. Total delay
  sums overlapping task waits. It is not elapsed wall time.
- The ready list protects 4096 pending timestamps indexed by Exec task ID.
  A collision replaces the old stamp and increments collisions. A mismatch
  cannot pair unrelated IDs. Freezing, removal and re-parking cancel a
  pending wake. Tasks already runnable at START, a thaw, a return from
  spinning or time-slice preemption do not start a wake measurement.
  Unfinished waits at STOP have no duration. A reversed clock increments
  backwards and contributes no sample.
- The delay excludes time waiting for a signal, device or timer before the
  wake. A slow wake alone cannot identify a lock owner or prove starvation.
  A high count of fast switches may also be expensive. Compare the same
  workload with recording off and on. Keep thread placement, data, build
  and external load fixed.
- The recorder uses static storage and no allocation, console output or
  extra scheduler locks. A disabled probe only tests admission. Kernel and
  command must agree on the version and size in `aros/stalltrace.h`.
  Each event line gives time in us, CPU, kind, task ID, priority, Exec
  state, flags, source CPU, delay in us, and what the CPU did since its
  previous decision: task ID, priority and length in us. Flags 1, 2 and 4
  indicate quantum expiry, front insertion and a valid delay. Flag 8 marks
  a known previous stretch, flag 16 an idle one (task ID 0). The first
  decision on a CPU after START has none.
  A bin gives destination CPU, inclusive lower edge in us and count.
  Positive bins double in width. The last starts at 2^30 us and is open.

## Timer contention

```
StallTrace TIMER CPUS 1
StallTrace TIMER CPUS 2
StallTrace TIMER CPUS 4
StallTrace TIMER CPUS 8
```

Choose counts up to the number of online CPUs, starting at CPU 0. For
each clock, one task per CPU performs 100000 calls. The reference is
ReadEClock at the batch boundaries. The test checks worker placement and
overlap and reports each CPU's wall time per call. Check overlap_ticks
against elapsed_ticks before comparing runs. Interrupts, preemption and
other users of timer.device contribute. This measures API cost under load,
not the hardware counter alone. Repeat each count and compare medians.

For TCP compare fixed-size transfers on loopback first, then the same
transfer to a local peer. Record bytes and wall time alongside each capture.
For a service workload, use the same starting image and compare round trips
and the time to the same user-visible milestone. Separate guest and physical
results. A change to a clock needs independent monotonicity, clock setting,
pause/resume and deadline tests.

## Host regression

`python3 test.py` compiles the recorder and command's capture and reporting
functions with simulated CPU IDs and a deterministic clock under ASan and
UBSan. It checks cross-CPU wakes, cancellation, filtering, collisions,
clock reversal, wrap, repeated capture during concurrent writes, text
round-trip, truncated input and Perfetto export. Guest tests must exercise
real scheduler transitions, timer workers and the command's build target.
