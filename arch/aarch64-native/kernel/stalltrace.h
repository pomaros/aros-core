/*
    Copyright (C) 2026 John KNIPPER
    Licensed under the AROS Public License (APL) Version 1.1.

    IRQ and FIQ are masked at every call. Each CPU writes its own log.
    Only hooks under TaskReady's write lock touch the shared wake table.
*/
#include <aros/stalltrace.h>

#ifndef CORE_SCHEDULER_TRACE_CLOCK
#define CORE_SCHEDULER_TRACE_CLOCK STALL_CLOCK_NONE
#endif
static struct StallTrace core_SchedulerTrace = { .clock = CORE_SCHEDULER_TRACE_CLOCK };
const struct StallControl core_StallControl = {
    STALL_VERSION, sizeof(struct StallTrace), &core_SchedulerTrace
};

_Static_assert(sizeof(((struct StallName *)0)->text) == sizeof(((struct StallLog *)0)->doing_name),
    "a running task's label is copied to the name table whole");

/* The label of a retained task, kept per CPU by ID */
static void core_RecordName(struct StallLog *log, uint32_t id, const char *text)
{
    struct StallName *name = &log->names[id % STALL_NAMES];

    if (!text[0])
        return;
    name->task = id;
    __builtin_memcpy(name->text, text, sizeof(name->text));
    name->text[sizeof(name->text) - 1] = 0;
}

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
    uint32_t prev = 0, prev_us = 0;
    int prev_priority = 0;
    char prev_name[sizeof(((struct StallLog *)0)->doing_name)];

    if (cpu >= STALL_CPUS || !CORE_SCHEDULER_TIME_AVAILABLE())
        return;

    /* Pair with the controller closing admission before it drains writers.
     * A late arrival never touches the log until it checks admission again. */
    slot = &t->cpu[cpu];
    __atomic_store_n(&slot->busy, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&t->state, __ATOMIC_SEQ_CST) != STALL_ON)
        goto done;

    prev_name[0] = 0;
    us = CORE_SCHEDULER_TIME_US();
    id = task && GetETask(task) ? GetETaskID(task) : 0;
    log = &slot->log;
    if (event == STALL_SWITCH)
        ++log->switches;
    if (event == STALL_WAKE)
        ++log->wakes;
    if (event == STALL_RUN)
        ++log->runs;

    if (id && (event == STALL_WAKE || event == STALL_RUN || event == STALL_CANCEL ||
        event == STALL_OFFER))
    {
        struct StallWake *w = &t->pending[id % STALL_PENDING];

        if (event == STALL_WAKE)
        {
            void *aff = GetIntETask(task) ? (void *)(IPTR)GetIntETask(task)->iet_CpuAffinity : NULL;

            if (w->task)
                ++log->collisions;
            w->us = us;
            w->cpu = cpu;
            w->offered = core_AffinityMatch(task, 1U << cpu) ? cpu : STALL_NO_CPU;
            w->priority = task->tc_Node.ln_Pri;
            w->mask = (IPTR)aff == TASKAFFINITY_ANY ? UINT32_MAX :
                (!aff || (IPTR)aff == TASKAFFINITY_ALL_BUT_SELF) ? 0 : ((uint32_t *)aff)[0];
            /* The ID last: a reader that sees it sees the rest */
            __atomic_store_n(&w->task, id, __ATOMIC_RELEASE);
        }
        else if (event == STALL_OFFER)
        {
            /* state carries the CPU the task was offered to */
            source = state;
            if (w->task == id)
                w->offered = state;
        }
        else if (w->task == id)
        {
            __atomic_store_n(&w->task, 0, __ATOMIC_RELEASE);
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

    /*
     * A decision ends what the CPU did since the previous one: running the
     * task it last dispatched, or idling. Kept for every decision, so a
     * retained one says what held the CPU while a task waited for it. An
     * idle CPU that looks at the ready list again keeps idling.
     */
    if (event == STALL_RUN || event == STALL_IDLE)
    {
        if (log->known && us >= log->since)
        {
            flags |= STALL_PREV | (log->idle ? STALL_IDLED : 0);
            prev = log->doing;
            prev_priority = log->doing_priority;
            prev_us = us - log->since > UINT32_MAX ? UINT32_MAX : (uint32_t)(us - log->since);
        }
        if (event == STALL_RUN || !log->known || !log->idle)
        {
            if (log->known && !log->idle && log->doing)
                __builtin_memcpy(prev_name, log->doing_name, sizeof(prev_name));
            log->known = 1;
            log->since = us;
            log->idle = event == STALL_IDLE;
            log->doing = event == STALL_RUN ? id : 0;
            log->doing_priority = event == STALL_RUN && task ? task->tc_Node.ln_Pri : 0;
            log->doing_name[0] = 0;
#ifdef CORE_SCHEDULER_READ_NAME
            /* A bounded label read while the run list still protects the
             * task. A later lookup by address could find it deleted. */
            if (event == STALL_RUN && id)
                CORE_SCHEDULER_READ_NAME((const char *)task->tc_Node.ln_Name,
                    log->doing_name, sizeof(log->doing_name));
#endif
        }
    }

    /* Filtering only affects retention. Count even sub-threshold wakes. */
    if (t->minimum && (!(flags & STALL_MATCH) || delay < t->minimum))
        goto done;
    /* The retained task's own label wins a shared slot */
    if (prev && prev_name[0])
        core_RecordName(log, prev, prev_name);
    if (event == STALL_RUN && id)
        core_RecordName(log, id, log->doing_name);
    entry = &log->events[log->written++ % STALL_ENTRIES];
    entry->us = us;
    entry->delay = delay;
    entry->task = id;
    entry->event = event;
    entry->state = state;
    entry->flags = flags;
    entry->source = source;
    entry->priority = task ? task->tc_Node.ln_Pri : 0;
    entry->prev = prev;
    entry->prev_priority = prev_priority;
    entry->prev_us = prev_us;
done:
    __atomic_store_n(&slot->busy, 0, __ATOMIC_RELEASE);
}

/* No clock, task lookup or writes when tracing is off. */
#define core_Trace(event, task, nextState, flags) do { \
    if (__builtin_expect(__atomic_load_n(&core_SchedulerTrace.state, __ATOMIC_RELAXED) == STALL_ON, 0)) \
        core_Record(event, task, nextState, flags); \
} while (0)
