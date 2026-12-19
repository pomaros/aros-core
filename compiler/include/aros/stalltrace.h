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
#define STALL_VERSION 1
#define STALL_CPUS 32
#define STALL_ENTRIES 256
#define STALL_PENDING 4096
#define STALL_BINS 32
#define STALL_NAMES 64

enum { STALL_OFF, STALL_CONTROL, STALL_ON };
enum { STALL_SWITCH, STALL_WAKE, STALL_RUN, STALL_IDLE, STALL_CANCEL };
enum { STALL_QUANTUM = 1, STALL_FIRST = 2, STALL_MATCH = 4 };

struct StallEvent
{
    uint64_t us, delay;
    uint32_t task;
    uint8_t event, state, flags, source;
    int8_t priority;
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
    struct StallName names[STALL_NAMES];
    struct StallEvent events[STALL_ENTRIES];
};

struct StallCPU
{
    uint32_t busy;
    struct StallLog log;
} __attribute__((aligned(128)));

struct StallWake
{
    uint64_t us;
    uint32_t task, cpu;
};

struct StallTrace
{
    uint32_t state, minimum;
    struct StallCPU cpu[STALL_CPUS];
    struct StallWake pending[STALL_PENDING];
};

struct StallControl
{
    uint32_t version, size;
    struct StallTrace *trace;
};

#endif
