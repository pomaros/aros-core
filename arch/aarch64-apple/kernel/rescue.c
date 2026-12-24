/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: The kernel sends its own log when the service that does it is
          silent; see <aros/apple/rescue.h>.

    Three callers. A CPU that halts calls AROSAppleKernelRescueHalt() after its
    report and never comes back: it sends the log for as long as the service
    does not; AROSAppleKernelStop() is the same for a CPU that halts without
    an exception. The timer interrupt calls AROSAppleKernelRescueTick(): it finds
    the service silent on a machine that still takes interrupts, says so once
    with what each CPU runs, and does one turn each time. A CPU that waits for a lock
    calls AROSAppleKernelLockWait() after each failed attempt: when nobody
    has released the lock for seconds, and this CPU's interrupts may be
    masked, it says which lock and sends the log while it goes on waiting.

    This code takes no lock and calls nothing outside the kernel's direct
    output: it runs when something else is stuck.
*/
#include <stddef.h>
#include <stdint.h>

#include <exec/tasks.h>
#include <aros/apple/rescue.h>
#include <aros/apple/runtime.h>

#include "cpu_monitor.h"
#include "kernel_intern.h"
#include "rescue.h"

extern void AROSAppleReadTaskName(const char *name, char *out, uint32_t capacity);
extern int AROSAppleKernelMapped(const void *address, uint32_t size);

/* The service turns at least every 50 ms. A halted CPU has nothing else to
 * do and takes over soon; the timer allows for a busy machine. */
#define RESCUE_HALT_SECONDS 3U
#define RESCUE_TICK_SECONDS 15U
#define RESCUE_LOCK_SECONDS 5U
#define RESCUE_CPUS 32U

struct AROSAppleKernelRescue AROSAppleKernelRescueControl = {
    AROS_APPLE_RESCUE_VERSION, sizeof(struct AROSAppleKernelRescue),
    NULL, NULL, 0, AROS_APPLE_RESCUE_FREE, 0
};

#ifndef RESCUE_COUNTER
static uint64_t rescue_counter(void)
{
    uint64_t now;

    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(now));
    return now;
}
static uint64_t rescue_frequency(void)
{
    uint64_t frequency;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency;
}
#define RESCUE_COUNTER() rescue_counter()
#define RESCUE_FREQUENCY() rescue_frequency()
#define RESCUE_FOREVER 1
#endif

/* The lock each CPU is waiting for, written by that CPU only. */
static struct {
    _Alignas(64) const void *volatile lock;
    const void *volatile caller;
    uint64_t since;
    uint32_t told;
} waits[RESCUE_CPUS];

/* The counter is read on another CPU than the beat: a beat may look later. */
static int silent(uint64_t seconds)
{
    int64_t since = (int64_t)(RESCUE_COUNTER() -
        __atomic_load_n(&AROSAppleKernelRescueControl.beat, __ATOMIC_RELAXED));

    return since > 0 && (uint64_t)since > seconds * RESCUE_FREQUENCY();
}

/*
 * One turn, by one CPU at a time. A claim nobody holds is taken for the turn
 * only: the service goes on as soon as it runs again. A service that stopped
 * inside its own turn still holds its claim. Taking that one is for good,
 * since nothing says the service will not go on from where it stopped: it
 * finds the claim gone at its next access to the hardware and stays there
 * (usbdev_platform.c). Until that access the two may overlap: this is a last
 * attempt, not a guarantee. Only a CPU that halted or a lock that is not
 * released for seconds asks for it, on a machine to be restarted anyway.
 */
static int turn(uint64_t seconds, int take)
{
    static uint32_t turning, taken;
    struct AROSAppleKernelRescue *r = &AROSAppleKernelRescueControl;
    void (*pump)(void *);
    uint32_t claim;
    int done = 0;

    if (__atomic_exchange_n(&turning, 1, __ATOMIC_ACQUIRE) != 0)
        return 0;
    if (!taken) {
        /* The service writes beat, then claims: whoever sees a new claim
         * sees that it is not silent. */
        claim = __atomic_load_n(&r->claim, __ATOMIC_ACQUIRE);
        if (!silent(seconds) || (claim != AROS_APPLE_RESCUE_FREE && !take) ||
            !__atomic_compare_exchange_n(&r->claim, &claim, AROS_APPLE_RESCUE_KERNEL,
                0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            goto out;
        taken = claim != AROS_APPLE_RESCUE_FREE;
    }
    pump = __atomic_load_n(&r->pump, __ATOMIC_ACQUIRE);
    if (pump != NULL) {
        pump(r->data);
        done = 1;
    }
    if (!taken)
        __atomic_store_n(&r->claim, AROS_APPLE_RESCUE_FREE, __ATOMIC_RELEASE);
out:
    __atomic_store_n(&turning, 0, __ATOMIC_RELEASE);
    return done;
}

void AROSAppleKernelRescueTick(void)
{
    struct AROSAppleKernelRescue *r = &AROSAppleKernelRescueControl;
    static volatile uint32_t reported;

    if (r->pump == NULL)
        return;
    if (!silent(RESCUE_TICK_SECONDS)) {
        if (reported != 0)
            __atomic_store_n(&reported, 0, __ATOMIC_RELAXED);
        return;
    }
    if (__atomic_exchange_n(&reported, 1, __ATOMIC_RELAXED) == 0) {
        __atomic_fetch_add(&r->rescues, 1, __ATOMIC_RELAXED);
        AROSAppleKernelRescueReport();
    }
    (void)turn(RESCUE_TICK_SECONDS, 0);
}

void AROSAppleKernelRescueHalt(void)
{
    struct AROSAppleKernelRescue *r = &AROSAppleKernelRescueControl;

    if (r->pump == NULL)
        return;
    __atomic_fetch_add(&r->rescues, 1, __ATOMIC_RELAXED);
    do {
        uint64_t start = RESCUE_COUNTER();

        (void)turn(RESCUE_HALT_SECONDS, 1);
        /* A host polls every few hundred microseconds at best. */
        while (RESCUE_COUNTER() - start < RESCUE_FREQUENCY() / 2000U)
            __asm__ volatile("yield");
    } while (RESCUE_FOREVER);
}

static void puts_direct(const char *text)
{
    while (*text != 0)
        AROSAppleKernelDebugPutDirect(*text++);
}

static void put_hex(uint64_t value)
{
    int shift = 60;

    puts_direct("0x");
    while (shift > 0 && ((value >> shift) & 15U) == 0)
        shift -= 4;
    for (; shift >= 0; shift -= 4)
        AROSAppleKernelDebugPutDirect("0123456789abcdef"[(value >> shift) & 15U]);
}

#if defined(__AROSEXEC_SMP__)
/* The lock most waits lead to, and what its owner itself waits for. */
static void report_memory_owner(void)
{
    struct AROSAppleMemoryOwner owner;

    if (!AROSAppleMemoryOwnerGet(&owner))
        return;
    puts_direct("[KI] page map lock: cpu ");
    put_hex(owner.cpu);
    puts_direct(" since ");
    put_hex(owner.microseconds);
    puts_direct(" us at ");
    put_hex((uint64_t)(uintptr_t)owner.caller);
    if (owner.waiting != 0) {
        puts_direct(owner.waiting == 1 ? " waits for the stop of cpus " :
            " waits for the return of cpus ");
        put_hex(owner.missing);
    }
    puts_direct("\n");
}
#endif

/* One line for each CPU: its task, what masks it, the lock it waits for. */
void AROSAppleKernelRescueReport(void)
{
    const struct AROSCPUTopology *topology = AROSCPUMonitorTopology();
    unsigned cpu;

    puts_direct("\n[KI] RESCUE by CPU ");
    put_hex(AROSCPUCurrentIndex());
    puts_direct(silent(RESCUE_HALT_SECONDS) ? ", the log service is silent\n" : "\n");
    for (cpu = 0; cpu < topology->count && cpu < RESCUE_CPUS; ++cpu) {
        struct Task *task = AROSCPUTask(cpu);
        const void *lock, *caller;
        uint32_t exclusions, interrupts;
        uint64_t seconds;
        char name[40];

        /* The task may have ended: its name is read where it is mapped. */
        AROSAppleReadTaskName(task != NULL && AROSAppleKernelMapped(task, sizeof(*task)) ?
            task->tc_Node.ln_Name : NULL, name, sizeof(name));
        AROSCPUMasks(cpu, &exclusions, &interrupts);
        puts_direct("[KI] cpu ");
        put_hex(cpu);
        puts_direct(AROSCPUIdle(cpu) ? " idle, last " : " ");
        put_hex((uint64_t)(uintptr_t)task);
        puts_direct(" ");
        puts_direct(name);
        puts_direct(" masks ");
        put_hex(exclusions);
        puts_direct("/");
        put_hex(interrupts);
        if (AROSAppleKernelLockWaited(cpu, &lock, &caller, &seconds)) {
            puts_direct(" waits ");
            put_hex(seconds);
            puts_direct(" s for ");
            put_hex((uint64_t)(uintptr_t)lock);
            puts_direct(" at ");
            put_hex((uint64_t)(uintptr_t)caller);
        }
        puts_direct("\n");
    }
#if defined(__AROSEXEC_SMP__)
    report_memory_owner();
#endif
}

static uintptr_t rescue_stop(void)
{
    AROSAppleKernelRescueReport();
    AROSAppleKernelBootDiagHalt(UINT64_C(0xb0070003));
    AROSAppleKernelRescueHalt();
    return 0;
}

/* Text first, straight from here: the rest may fail on what is broken. */
_Noreturn void AROSAppleKernelStop(const char *where, unsigned line)
{
    puts_direct("\n[KI] STOP in ");
    puts_direct(where);
    puts_direct(" line ");
    put_hex(line);
    puts_direct("\n");
    (void)AROSAppleRuntimeSupervisor(rescue_stop);
    for (;;)
        __asm__ volatile("wfe");
}

static uintptr_t rescue_lock_report(void)
{
    AROSAppleKernelRescueReport();
    return 1;
}

static uintptr_t rescue_lock_turn(void)
{
    return (uintptr_t)turn(RESCUE_HALT_SECONDS, 1);
}

/* A wait that has no lock of its own to name, already said on the log. */
void AROSAppleKernelRescueStuck(void)
{
    if (AROSAppleKernelRescueControl.pump != NULL)
        (void)AROSAppleRuntimeSupervisor(rescue_lock_turn);
}

/*
 * lock NULL: the wait is over. A task can wait here at EL0 and be switched
 * out or moved to another CPU: its record then belongs to whoever waits there
 * next, so the worst it does is start a count again. The turn itself runs in
 * supervisor mode, where nothing can switch it out with the claim taken.
 */
void AROSAppleKernelLockWait(const void *lock, const void *caller)
{
    unsigned cpu = AROSCPUCurrentIndex();

    if (cpu >= RESCUE_CPUS)
        return;
    if (lock == NULL || waits[cpu].lock != lock) {
        waits[cpu].caller = caller;
        waits[cpu].told = 0;
        waits[cpu].since = RESCUE_COUNTER();
        waits[cpu].lock = lock;
        return;
    }
    if (waits[cpu].told == 0) {
        if (RESCUE_COUNTER() - waits[cpu].since < RESCUE_LOCK_SECONDS * RESCUE_FREQUENCY())
            return;
        waits[cpu].told = 1;
        (void)AROSAppleRuntimeSupervisor(rescue_lock_report);
    }
    AROSAppleKernelRescueStuck();
}

int AROSAppleKernelLockWaited(unsigned cpu, const void **lock, const void **caller,
    uint64_t *seconds)
{
    if (cpu >= RESCUE_CPUS || waits[cpu].lock == NULL)
        return 0;
    *lock = waits[cpu].lock;
    *caller = waits[cpu].caller;
    *seconds = (RESCUE_COUNTER() - waits[cpu].since) / RESCUE_FREQUENCY();
    return 1;
}
