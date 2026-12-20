/*
    Copyright (C) 2026 John KNIPPER
    Licensed under the AROS Public License (APL) Version 1.1.

    Scheduler trace shared by kernel.resource and C:StallTrace.
    No kernel pointers or task names are stored in the events.
*/
#ifndef AROS_STALLTRACE_H
#define AROS_STALLTRACE_H

#include <stdint.h>

#define KATTR_StallTrace (KATTR_Private + 5)
#define STALL_VERSION 3
#define STALL_CPUS 32
#define STALL_ENTRIES 256
#define STALL_PENDING 4096
#define STALL_BINS 32
#define STALL_NAMES 64

enum { STALL_OFF, STALL_CONTROL, STALL_ON };
/* STALL_OFFER: a woken task was offered to another CPU by IPI; the event's
 * source is that CPU. */
enum { STALL_SWITCH, STALL_WAKE, STALL_RUN, STALL_IDLE, STALL_CANCEL, STALL_OFFER };
#define STALL_NO_CPU 0xff
/* How C:StallTrace reads the trace's clock to age the pending wakes */
enum { STALL_CLOCK_NONE, STALL_CLOCK_CNTVCT_US };
/* STALL_PREV: the event names what this CPU did before the decision, since
 * its previous decision: the task it ran, or idle with STALL_IDLED. */
enum { STALL_QUANTUM = 1, STALL_FIRST = 2, STALL_MATCH = 4, STALL_PREV = 8, STALL_IDLED = 16 };

struct StallEvent
{
    uint64_t us, delay;
    uint32_t task;
    uint8_t event, state, flags, source;
    int8_t priority, prev_priority;
    uint32_t prev, prev_us;
};

struct StallName
{
    uint32_t task;
    char text[44];
};

struct StallLog
{
    uint64_t written, switches, runs, wakes, matched, total, longest;
    uint64_t collisions, cancelled, backwards;
    uint64_t bins[STALL_BINS]; /* zero, 1, 2..3, 4..7, ... */
    /* What this CPU has done since its last decision (dispatch or idle) */
    uint64_t since;
    uint32_t doing;         /* task ID, 0 while idle */
    uint8_t known, idle;
    int8_t doing_priority;
    char doing_name[44];
    struct StallName names[STALL_NAMES];
    struct StallEvent events[STALL_ENTRIES];
};

struct StallCPU
{
    uint32_t busy;
    struct StallLog log;
} __attribute__((aligned(128)));

/* A wake not yet matched by a dispatch: the task is ready and has not run */
struct StallWake
{
    uint64_t us;
    uint32_t task, mask;    /* mask: the task's first 32 CPUs */
    uint8_t cpu, offered;   /* the waking CPU; the CPU it was offered to, or STALL_NO_CPU */
    int8_t priority;
    uint8_t reserved;
};

struct StallTrace
{
    uint32_t state, minimum, clock, reserved;
    struct StallCPU cpu[STALL_CPUS];
    struct StallWake pending[STALL_PENDING];
};

struct StallControl
{
    uint32_t version, size;
    struct StallTrace *trace;
};

#endif
