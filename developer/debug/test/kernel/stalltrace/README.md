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
intervals and, from PENDING or WATCH output, a "pending" slice for each task
still waiting to run. A task may migrate. A zero duration is below the
clock's resolution. An idle event is a decision, not a measurement of idle
time.

## Pending wakes

A task that was woken and has not run yet has no delay sample: the delay is
measured at dispatch. PENDING lists these tasks while a capture runs.

```
StallTrace START
StallTrace PENDING OLDER 1000
```

Each `wait` line gives the wake time in us, task ID, priority, the CPU that
woke it, the CPU it was offered to, its affinity mask and its age in us.
The offered CPU is the waking CPU when the task may run there, or the idle
CPU the scheduler signalled by IPI (an `offer` event in the timeline). 255
means none: the task waits for a CPU in its mask to look at the ready list.
The mask holds the task's first 32 CPUs; ffffffff means any CPU, 0 a task
with no mask or one that excludes its creator's CPU. OLDER lists only waits
of at least that many us. The age needs a clock the command can read: the
header's clock field is 1 on Apple targets (CNTVCT) and 0 elsewhere, where
ages read 0.

WATCH is the watchdog. It polls the pending wakes and, at the first one
older than OLDER (default 100000 us), stops the capture and prints the
pending wakes, then the stopped capture as DUMP does. CTRL-C stops it
without a report.

```
StallTrace START
Run >RAM:watch.txt StallTrace WATCH OLDER 200000 EVERY 50 CPU 1
```

EVERY is the polling period in ms (default 100). CPU pins the watchdog to
that CPU, so that a starved CPU 0 does not starve the watchdog too. After
a report the capture is stopped: STOP is refused and DUMP prints it again,
without the pending lines. analyze.py reads the watch report, lists its
waits under "Woken and not yet run" and draws them.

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
  decision on a CPU after START has none. In an `offer` event the source
  CPU is the CPU offered the task.
- The pending wakes are read without the ready list lock. The command
  checks the task ID before and after copying an entry, so an entry can
  be missed or a just-dispatched task listed, not mixed with another's.
  A bin gives destination CPU, inclusive lower edge in us and count.
  Positive bins double in width. The last starts at 2^30 us and is open.

## A dump from a stopped system

When the system freezes, no command runs to write a file. START and WATCH
print the trace's address and size on the debug console:

```
[StallTrace] trace=0x530da200 bytes=540800 version=3
```

A debugger attached to the stopped system (the m1n1 hypervisor's GDB server,
or QEMU's `--gdb` stub) reads those bytes, and `decode.py` turns them into
the command's text with the command's own report code, pending wakes
included. A wait's age is measured from the newest event in the dump, or
from `--now`.

```
(lldb) memory read --force --binary --outfile trace.bin --count 540800 0x530da200
python3 decode.py trace.bin > stopped.txt
python3 analyze.py stopped.txt --perfetto stopped.json
```

`decode.py --size` prints the size the dump must have. A dump of a running
capture is not atomic: events written while it is read may be torn.

## GUI pipeline

A GPUI program built with gpui_aros records its pipeline when started with
`GPUI_AROS_TIMELINE=<file>`: input event (input.device time), park and wake
of the run loop with the signals that woke it, the refresh ticks of its
frame clock with the refreshes skipped before each, dispatch, frame build,
draw,
and for the GPU renderer surface acquisition, submission, completion and
presentation. The file names the GUI task's ID and uses this trace's clock
on AArch64, so the analyzer can merge it.

```
StallTrace START
(run the GUI with GPUI_AROS_TIMELINE=RAM:gui.txt and reproduce)
StallTrace STOP >RAM:timeline.txt
python3 analyze.py timeline.txt --gui gui.txt --perfetto trace.json
```

With a watchdog running, the watch report is the capture to analyze.

The report gives, per input kind, the time from the input event to the
first frame presented after its dispatch, and for the slowest events the
time from the input to each stage: wake, dispatch, frame, draw, submit,
present, GPU done. A dash marks a stage that did not happen; a wake before
the input means the task was already awake. An input that changes nothing
waits for the next frame drawn for another reason, so compare like kinds.
After a freeze, the ring's address and size are on the debug console
(`[GPUI] timeline ring=0x... bytes=...`); `--gui-ring` reads a raw dump of
it, including the marks the writer thread had not saved.
In Perfetto, process 3 holds the GUI task's stages on the track of its ID,
the refresh ticks as instants, and the GPU frames from submission to
completion. A park with no timeout (the frame clock paused) has none in
its arguments. GPU completion is the
time wgpu saw it, at its next poll of the device. Several `--gui` files can
be merged; `--gui` alone reports without a capture. Captures of versions 2
and 3 are accepted.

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
round-trip, truncated input and Perfetto export, the pending wakes of a
pinned task offered to another CPU and their report, a raw dump decoded
back to text, and a GUI timeline, as a file and as a ring dump, merged with
a capture. Guest tests must exercise
real scheduler transitions, timer workers and the command's build target.
