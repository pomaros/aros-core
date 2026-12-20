/*
    Copyright (C) 2026 John KNIPPER
    Licensed under the AROS Public License (APL) Version 1.1.

    Desc: Capture the scheduler's decisions and measure timer reads on SMP.
*/
#include <aros/kernel.h>
#include <aros/stalltrace.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/timer.h>
#include <proto/task.h>
#include <resources/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int __nocommandline = 1;
APTR KernelBase;
struct Device *TimerBase;
const char version[] = "$VER: StallTrace 3.0 (20.12.2026)";

/* Never read the log of a running capture. No DOS output, allocation or
 * task enumeration until control has been released. */
static BOOL capture(struct StallTrace *t, BOOL start, BOOL stop, ULONG minimum,
    struct StallLog *snapshot)
{
    uint32_t expected = stop ? STALL_ON : STALL_OFF;

    if (!__atomic_compare_exchange_n(&t->state, &expected, STALL_CONTROL, FALSE,
        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        return FALSE;

    for (unsigned cpu = 0; cpu < STALL_CPUS; ++cpu)
    {
        unsigned tries = 0;
        while (__atomic_load_n(&t->cpu[cpu].busy, __ATOMIC_SEQ_CST))
        {
            if (++tries == 1000000)
            {
                __atomic_store_n(&t->state, expected, __ATOMIC_RELEASE);
                return FALSE;
            }
        }
    }
    for (unsigned cpu = 0; cpu < STALL_CPUS; ++cpu)
    {
        struct StallLog *log = &t->cpu[cpu].log;
        if (start)
            memset(log, 0, sizeof(*log));
        else
            memcpy(&snapshot[cpu], log, sizeof(*log));
    }
    if (start)
    {
        memset(t->pending, 0, sizeof(t->pending));
        t->minimum = minimum;
    }
    __atomic_store_n(&t->state, start ? STALL_ON : STALL_OFF, __ATOMIC_RELEASE);
    return TRUE;
}

/* The trace's clock, as the kernel reads it; 0 if this command cannot */
static uint64_t trace_now(const struct StallTrace *t)
{
#if defined(__aarch64__)
    if (t->clock == STALL_CLOCK_CNTVCT_US)
    {
        uint64_t ticks, hz;
        __asm__ volatile("mrs %0,cntvct_el0; mrs %1,cntfrq_el0":"=r"(ticks),"=r"(hz));
        return hz ? (ticks / hz) * 1000000U + (ticks % hz) * 1000000U / hz : 0;
    }
#endif
    (void)t;
    return 0;
}

struct Pending
{
    struct StallWake w;
    uint64_t age;
};

/* The wakes no dispatch has matched yet, read live: a task woken and never
 * run leaves no completed delay. Entries change under us; one read twice
 * with the same ID and stamp is kept. Oldest first. */
static unsigned pending(const struct StallTrace *t, uint64_t older, struct Pending *out, uint64_t *now)
{
    unsigned count = 0;

    *now = trace_now(t);
    for (unsigned i = 0; i < STALL_PENDING; ++i)
    {
        const struct StallWake *w = &t->pending[i];
        struct StallWake copy;
        uint32_t id = __atomic_load_n(&w->task, __ATOMIC_ACQUIRE);

        if (!id)
            continue;
        memcpy(&copy, (const void *)w, sizeof(copy));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (copy.task != id || __atomic_load_n(&w->task, __ATOMIC_ACQUIRE) != id || w->us != copy.us)
            continue;
        uint64_t age = *now && *now >= copy.us ? *now - copy.us : 0;
        if (*now && age < older)
            continue;
        unsigned j = count++;
        while (j && out[j - 1].age < age)
        {
            out[j] = out[j - 1];
            --j;
        }
        out[j].w = copy;
        out[j].age = age;
    }
    return count;
}

/* Names of live tasks by ETask ID, from task.resource's list */
static void pending_names(const struct Pending *p, unsigned count)
{
    struct Library *TaskResBase = OpenResource("task.resource");
    struct TaskList *list;
    struct Task *task;

    if (!TaskResBase || !(list = LockTaskList(LTF_ALL)))
        return;
    while ((task = NextTaskEntry(list, LTF_ALL)))
    {
        struct ETask *et = GetETask(task);
        if (!et)
            continue;
        for (unsigned i = 0; i < count; ++i)
            if (p[i].w.task == et->et_UniqueID)
            {
                char text[44];
                const char *name = task->tc_Node.ln_Name ? task->tc_Node.ln_Name : "";
                strncpy(text, name, sizeof(text) - 1);
                text[sizeof(text) - 1] = 0;
                for (char *c = text; *c; ++c)
                    if ((unsigned char)*c < 32) *c = ' ';
                printf("name %u %s\n", (unsigned)p[i].w.task, text);
                break;
            }
    }
    UnLockTaskList(list, LTF_ALL);
}

static void pending_report(const struct Pending *p, unsigned count, uint64_t now)
{
    printf("pending now=%llu count=%u\n", (unsigned long long)now, count);
    pending_names(p, count);
    for (unsigned i = 0; i < count; ++i)
        printf("wait %llu %u %d %u %u 0x%08x %llu\n", (unsigned long long)p[i].w.us,
            (unsigned)p[i].w.task, (int)p[i].w.priority, (unsigned)p[i].w.cpu,
            (unsigned)p[i].w.offered, (unsigned)p[i].w.mask,
            now ? (unsigned long long)p[i].age : 0ULL);
}


static void names(const struct StallLog *snapshot)
{
    for (unsigned cpu = 0; cpu < STALL_CPUS; ++cpu)
        for (unsigned i = 0; i < STALL_NAMES; ++i)
        {
            const struct StallName *name = &snapshot[cpu].names[i];
            if (name->task)
            {
                char text[sizeof(name->text)];
                memcpy(text, name->text, sizeof(text));
                text[sizeof(text)-1] = 0;
                for (char *p = text; *p; ++p)
                    if ((unsigned char)*p < 32) *p = ' ';
                printf("name %u %s\n", (unsigned)name->task, text);
            }
        }
}

static void report(const struct StallLog *snapshot, BOOL summary,
    const struct Pending *waits, unsigned count, uint64_t now)
{
    static const char *const events[] = {"switch", "wake", "run", "idle", "cancel", "offer"};
    printf("StallTrace v%u unit=us capacity=%u\n", STALL_VERSION, STALL_ENTRIES);
    if (waits)
        pending_report(waits, count, now);
    if (snapshot && !summary)
        names(snapshot);
    for (unsigned i = 0; snapshot && i < STALL_CPUS; ++i)
    {
        const struct StallLog *log = &snapshot[i];
        uint64_t first = log->written > STALL_ENTRIES ? log->written - STALL_ENTRIES : 0;
        if (!(log->runs || log->wakes || log->switches || log->written || log->cancelled))
            continue;
        printf("cpu=%u switches=%llu runs=%llu wakes=%llu matched=%llu total_us=%llu "
            "max_us=%llu collisions=%llu cancelled=%llu backwards=%llu overwritten=%llu\n",
            i, (unsigned long long)log->switches, (unsigned long long)log->runs,
            (unsigned long long)log->wakes, (unsigned long long)log->matched,
            (unsigned long long)log->total, (unsigned long long)log->longest,
            (unsigned long long)log->collisions, (unsigned long long)log->cancelled,
            (unsigned long long)log->backwards, (unsigned long long)first);
        for (unsigned b = 0; b < STALL_BINS; ++b)
            if (log->bins[b])
                printf("bin %u %u %llu\n", i, b ? 1U << (b-1) : 0, (unsigned long long)log->bins[b]);
        if (summary)
            continue;
        for (uint64_t j = first; j < log->written; ++j)
        {
            const struct StallEvent *e = &log->events[j % STALL_ENTRIES];
            printf("event %llu %u %s %u %d %u %u %u %llu %u %d %u\n",
                (unsigned long long)e->us, i, e->event <= STALL_OFFER ? events[e->event] : "?",
                (unsigned)e->task, (int)e->priority, e->state, e->flags, e->source,
                (unsigned long long)e->delay, (unsigned)e->prev, (int)e->prev_priority,
                (unsigned)e->prev_us);
        }
    }
    puts("StallTrace end");
}

#define CALLS 100000
struct Worker
{
    struct Task *task;
    unsigned method, ready, done, cpu, last;
    uint64_t start, end;
};
static struct Worker workers[8];

static uint64_t ticks(void)
{
    struct EClockVal v;
    ReadEClock(&v);
    return ((uint64_t)v.ev_hi << 32) | v.ev_lo;
}

static void reader(struct Worker *w)
{
    struct timeval tv;
    struct EClockVal v;

    w->cpu = KrnGetCPUNumber();
    __atomic_store_n(&w->ready, 1, __ATOMIC_RELEASE);
    Wait(SIGF_SINGLE);
    w->start = ticks();
    switch (w->method)
    {
    case 0:
        for (unsigned i = 0; i < CALLS; ++i) ReadEClock(&v);
        break;
    case 1:
        for (unsigned i = 0; i < CALLS; ++i) GetUpTime(&tv);
        break;
    case 2:
        for (unsigned i = 0; i < CALLS; ++i) GetSysTime(&tv);
        break;
    }
    w->end = ticks();
    w->last = KrnGetCPUNumber();
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    for (;;) Wait(0);
}

static BOOL benchmark(unsigned count, unsigned method, ULONG hz)
{
    static const char *const label[] = {"ReadEClock", "GetUpTime", "GetSysTime"};
    uint64_t begin = 0, end = UINT64_MAX;
    unsigned made = 0;
    BOOL ok = TRUE;

    memset(workers, 0, sizeof(workers));
    for (; made < count; ++made)
    {
        APTR mask = KrnAllocCPUMask();
        struct Worker *w = &workers[made];
        if (!mask) break;
        KrnGetCPUMask(made, mask);
        w->method = method;
        w->task = NewCreateTask(TASKTAG_NAME, (IPTR)"StallTrace.timer",
            TASKTAG_PC, (IPTR)reader, TASKTAG_ARG1, (IPTR)w,
            TASKTAG_PRI, (IPTR)0, TASKTAG_STACKSIZE, 32768,
            TASKTAG_AFFINITY, (IPTR)mask, TAG_DONE);
        if (!w->task) break;
    }
    ok = made == count;
    for (unsigned i = 0; i < made && ok; ++i)
    {
        for (unsigned j = 0; j < 100 && !__atomic_load_n(&workers[i].ready, __ATOMIC_ACQUIRE); ++j)
            Delay(1);
        ok = __atomic_load_n(&workers[i].ready, __ATOMIC_ACQUIRE) && workers[i].cpu == i;
    }
    /* Wake remote CPUs first. The worker on this CPU can preempt us. */
    unsigned self = KrnGetCPUNumber();
    for (unsigned i = 0; i < made; ++i)
        if (i != self) Signal(workers[i].task, SIGF_SINGLE);
    if (self < made) Signal(workers[self].task, SIGF_SINGLE);
    for (unsigned i = 0; i < made; ++i)
    {
        struct Worker *w = &workers[i];
        for (unsigned j = 0; j < 500 && !__atomic_load_n(&w->done, __ATOMIC_ACQUIRE); ++j)
            Delay(1);
        if (!__atomic_load_n(&w->done, __ATOMIC_ACQUIRE) || w->last != i || w->end <= w->start)
            ok = FALSE;
        RemTask(w->task);
        if (w->start > begin) begin = w->start;
        if (w->end < end) end = w->end;
    }
    if (!ok || end <= begin)
        return FALSE;
    for (unsigned i = 0; i < count; ++i)
    {
        uint64_t elapsed = workers[i].end - workers[i].start;
        printf("timer %s cpus=%u cpu=%u calls=%u elapsed_ticks=%llu overlap_ticks=%llu hz=%lu ns_per_call=%llu\n",
            label[method], count, i, CALLS, (unsigned long long)elapsed,
            (unsigned long long)(end - begin), (unsigned long)hz,
            (unsigned long long)(elapsed * 1000000000ULL / hz / CALLS));
    }
    return TRUE;
}

static BOOL timers(unsigned count)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *io = port ? (struct timerequest *)CreateIORequest(port, sizeof(*io)) : NULL;
    BOOL ok = FALSE;
    if (io && !OpenDevice(TIMERNAME, UNIT_MICROHZ, (struct IORequest *)io, 0))
    {
        struct EClockVal v;
        TimerBase = io->tr_node.io_Device;
        ULONG hz = ReadEClock(&v);
        ok = hz && count <= KrnGetCPUCount();
        for (unsigned m = 0; m < 3 && ok; ++m)
            ok = benchmark(count, m, hz);
        CloseDevice((struct IORequest *)io);
    }
    if (io) DeleteIORequest((struct IORequest *)io);
    if (port) DeleteMsgPort(port);
    return ok;
}

/* Run on one CPU: a watchdog away from the CPU it watches */
static BOOL pin(ULONG cpu)
{
    struct Library *TaskResBase = OpenResource("task.resource");
    APTR mask = cpu < KrnGetCPUCount() ? KrnAllocCPUMask() : NULL;
    BOOL ok = FALSE;

    if (TaskResBase && mask)
    {
        KrnGetCPUMask(cpu, mask);
        ok = SetTaskAffinity(FindTask(NULL), mask) != 0;
        /* Moved off another CPU at the next switch */
        Delay(1);
        ok = ok && KrnGetCPUNumber() == cpu;
    }
    if (mask)
        KrnFreeCPUMask(mask);
    return ok;
}

static struct Pending found[STALL_PENDING];

/* PENDING: what waits now. WATCH: poll until a wake is OLDER than the bound,
 * then stop the capture, so the history up to the stall is kept, and report
 * both. */
static int watch(struct StallTrace *t, BOOL loop, uint64_t older, ULONG every, struct StallLog *copy)
{
    uint64_t now;
    unsigned count;

    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != STALL_ON)
    {
        PutStr("StallTrace: no capture running (START first)\n");
        return RETURN_ERROR;
    }
    if (loop)
        printf("StallTrace watching older_us=%llu every_ms=%lu cpu=%u trace=%p clock=%u\n",
            (unsigned long long)older, (unsigned long)every, (unsigned)KrnGetCPUNumber(), t, (unsigned)t->clock);
    fflush(stdout);
    for (;;)
    {
        count = pending(t, older, found, &now);
        if (!loop || count)
            break;
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            PutStr("StallTrace: watch stopped\n");
            return RETURN_WARN;
        }
        Delay(every / 20 ? every / 20 : 1);
    }
    if (loop && !capture(t, FALSE, TRUE, 0, copy))
        PutStr("StallTrace: could not stop the capture\n");
    report(loop ? copy : NULL, FALSE, found, count, now);
    return RETURN_OK;
}

/* The trace's address on the debug console, where a hypervisor transcript
 * keeps it when the system freezes before any file is written: a debugger
 * dumps that many bytes and decode.py reads them. */
static void announce(const struct StallTrace *t)
{
    char line[96];
    snprintf(line, sizeof(line), "[StallTrace] trace=0x%llx bytes=%u version=%u\n",
        (unsigned long long)(IPTR)t, (unsigned)sizeof(*t), (unsigned)STALL_VERSION);
    for (const char *c = line; *c; ++c)
        RawPutChar(*c);
}

int main(void)
{
    enum { START, STOP, DUMP, MINUS, SUMMARY, TIMER, CPUS, PENDING, WATCH, OLDER, EVERY, CPU, ARG_COUNT };
    SIPTR a[ARG_COUNT] = {0};
    struct RDArgs *rd = ReadArgs("START/S,STOP/S,DUMP/S,MINUS/K/N,SUMMARY/S,TIMER/S,CPUS/K/N,"
        "PENDING/S,WATCH/S,OLDER/K/N,EVERY/K/N,CPU/K/N", a, NULL);
    int rc = RETURN_ERROR;
    if (!rd)
    {
        PrintFault(IoErr(), "StallTrace");
        return rc;
    }
    LONG minimum = a[MINUS] ? *(LONG *)a[MINUS] : 0;
    LONG count = a[CPUS] ? *(LONG *)a[CPUS] : 1;
    LONG older = a[OLDER] ? *(LONG *)a[OLDER] : (a[WATCH] ? 100000 : 0);
    LONG every = a[EVERY] ? *(LONG *)a[EVERY] : 100;
    KernelBase = OpenResource("kernel.resource");
    if (!KernelBase || !!a[START] + !!a[STOP] + !!a[DUMP] + !!a[TIMER] + !!a[PENDING] + !!a[WATCH] != 1 ||
        minimum < 0 || (a[MINUS] && !a[START]) || (a[SUMMARY] && !(a[STOP] || a[DUMP])) ||
        (a[CPUS] && !a[TIMER]) || count < 1 || count > 8 || older < 0 || every < 1 ||
        ((a[OLDER] || a[CPU]) && !(a[PENDING] || a[WATCH])) || (a[EVERY] && !a[WATCH]))
        PutStr("StallTrace START [MINUS n] | STOP [SUMMARY] | DUMP [SUMMARY] | TIMER [CPUS 1..8] |\n"
            "           PENDING [OLDER us] [CPU n] | WATCH [OLDER us] [EVERY ms] [CPU n]\n");
    else if (a[CPU] && !pin(*(ULONG *)a[CPU]))
        PutStr("StallTrace: cannot run on that CPU\n");
    else if (a[TIMER])
    {
        if (timers(count)) rc = RETURN_OK;
        else PutStr("StallTrace: timer test failed, check CPU count and worker overlap\n");
    }
    else
    {
        IPTR attr = KrnGetSystemAttr(KATTR_StallTrace);
        const struct StallControl *ctl = (const struct StallControl *)attr;
        if (!attr || attr == (IPTR)-1 || ctl->version != STALL_VERSION ||
            ctl->size != sizeof(struct StallTrace) || !ctl->trace)
            PutStr("StallTrace: unsupported kernel\n");
        else if (a[PENDING] || a[WATCH])
        {
            /* Allocated before a stall, not when it is found */
            struct StallLog *copy = a[WATCH] ? malloc(sizeof(*copy) * STALL_CPUS) : NULL;
            if (a[WATCH] && !copy)
                PutStr("StallTrace: out of memory\n");
            else
            {
                if (a[WATCH])
                    announce(ctl->trace);
                rc = watch(ctl->trace, !!a[WATCH], (uint64_t)older, (ULONG)every, copy);
                if (fflush(stdout) || ferror(stdout)) rc = RETURN_ERROR;
            }
            free(copy);
        }
        else
        {
            struct StallLog *copy = a[START] ? NULL : malloc(sizeof(*copy) * STALL_CPUS);
            if (!a[START] && !copy)
                PutStr("StallTrace: out of memory\n");
            else if (!capture(ctl->trace, !!a[START], !!a[STOP], minimum, copy))
                PutStr("StallTrace: busy or wrong state (START/DUMP when stopped, STOP when running)\n");
            else
            {
                if (a[START])
                {
                    announce(ctl->trace);
                    printf("StallTrace started minimum_us=%ld\n", (long)minimum);
                }
                else report(copy, !!a[SUMMARY], NULL, 0, 0);
                if (!fflush(stdout) && !ferror(stdout)) rc = RETURN_OK;
            }
            free(copy);
        }
    }
    FreeArgs(rd);
    return rc;
}
