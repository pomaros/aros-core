/*
    Copyright (C) 2026 John KNIPPER
    Licensed under the AROS Public License (APL) Version 1.1.

    IRQ and FIQ are masked at every call. Each CPU writes its own log.
    Only hooks under TaskReady's write lock touch the shared wake table.
*/
#include <aros/stalltrace.h>

static struct StallTrace core_SchedulerTrace;
const struct StallControl core_StallControl = {
    STALL_VERSION, sizeof(struct StallTrace), &core_SchedulerTrace
};

static void __attribute__((noinline)) core_Record(unsigned event, struct Task *task,
    unsigned state, unsigned flags)
{
    struct StallTrace *t = &core_SchedulerTrace;
    unsigned cpu = GetCPUNumber();
    struct StallCPU *slot;
    struct StallLog *log;
    struct StallEvent *entry;
    uint64_t us, delay = 0;
    unsigned id, source = cpu;

    if (cpu >= STALL_CPUS || !CORE_SCHEDULER_TIME_AVAILABLE())
        return;

    /* Pair with the controller closing admission before it drains writers.
     * A late arrival never touches the log until it checks admission again. */
    slot = &t->cpu[cpu];
    __atomic_store_n(&slot->busy, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&t->state, __ATOMIC_SEQ_CST) != STALL_ON)
        goto done;

    us = CORE_SCHEDULER_TIME_US();
    id = task && GetETask(task) ? GetETaskID(task) : 0;
    log = &slot->log;
    if (event == STALL_SWITCH)
        ++log->switches;
    if (event == STALL_WAKE)
        ++log->wakes;
    if (event == STALL_RUN)
        ++log->runs;

    if (id && (event == STALL_WAKE || event == STALL_RUN || event == STALL_CANCEL))
    {
        struct StallWake *w = &t->pending[id % STALL_PENDING];

        if (event == STALL_WAKE)
        {
            if (w->task)
                ++log->collisions;
            w->task = id;
            w->cpu = cpu;
            w->us = us;
        }
        else if (w->task == id)
        {
            w->task = 0;
            if (event == STALL_CANCEL)
                ++log->cancelled;
            else if (us < w->us)
                ++log->backwards;
            else
            {
                unsigned bin;
                delay = us - w->us;
                source = w->cpu;
                flags |= STALL_MATCH;
                ++log->matched;
                log->total += delay;
                if (delay > log->longest)
                    log->longest = delay;
                bin = delay ? 64 - __builtin_clzll(delay) : 0;
                ++log->bins[bin < STALL_BINS ? bin : STALL_BINS - 1];
            }
        }
    }

    /* Filtering only affects retention. Count even sub-threshold wakes. */
    if (t->minimum && (!(flags & STALL_MATCH) || delay < t->minimum))
        goto done;
#ifdef CORE_SCHEDULER_READ_NAME
    /* Capture a bounded label while the run list still protects the task.
     * A later lookup by address could dereference a deleted task. */
    if (event == STALL_RUN && id)
    {
        struct StallName *name = &log->names[id % STALL_NAMES];
        if (name->task != id)
        {
            name->task = id;
            CORE_SCHEDULER_READ_NAME((const char *)task->tc_Node.ln_Name,
                name->text, sizeof(name->text));
        }
    }
#endif
    entry = &log->events[log->written++ % STALL_ENTRIES];
    entry->us = us;
    entry->delay = delay;
    entry->task = id;
    entry->event = event;
    entry->state = state;
    entry->flags = flags;
    entry->source = source;
    entry->priority = task ? task->tc_Node.ln_Pri : 0;
done:
    __atomic_store_n(&slot->busy, 0, __ATOMIC_RELEASE);
}

/* No clock, task lookup or writes when tracing is off. */
#define core_Trace(event, task, nextState, flags) do { \
    if (__builtin_expect(__atomic_load_n(&core_SchedulerTrace.state, __ATOMIC_RELAXED) == STALL_ON, 0)) \
        core_Record(event, task, nextState, flags); \
} while (0)
