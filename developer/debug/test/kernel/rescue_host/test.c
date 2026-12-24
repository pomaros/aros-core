/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: Host test of arch/aarch64-apple/kernel/rescue.c: when the kernel
          turns the log service's engine itself, and when it must not.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t now;
static int halt_turns;

#define FREQUENCY UINT64_C(24000000)
#define SECOND FREQUENCY
/* The halted CPU's own wait reads the counter: let it move. */
#define RESCUE_COUNTER() (now += 1000)
#define RESCUE_FREQUENCY() FREQUENCY
#define RESCUE_FOREVER (--halt_turns > 0)
#include "rescue.c"

static struct AROSCPUTopology topology;
static struct Task task = { { "Chromium" } };
static unsigned current;
static int calls, calls_at, overlapped, failures;
static char out[4096];
static size_t used;
static struct AROSAppleKernelRescue *const control = &AROSAppleKernelRescueControl;

const struct AROSCPUTopology *AROSCPUMonitorTopology(void) { return &topology; }
unsigned AROSCPUCurrentIndex(void) { return current; }
int AROSCPUIdle(unsigned cpu) { return cpu == 1; }
void *AROSCPUTask(unsigned cpu) { return cpu == 2 ? NULL : &task; }
static int page_map_owned = 1;
int AROSAppleMemoryOwnerGet(struct AROSAppleMemoryOwner *owner)
{
    if (!page_map_owned)
        return 0;
    *owner = (struct AROSAppleMemoryOwner){ (const void *)0x1230, 6000000, 2, 1, 0x20 };
    return 1;
}
void AROSCPUMasks(unsigned cpu, uint32_t *exclusions, uint32_t *interrupts)
{
    *exclusions = cpu;
    *interrupts = 0;
}
int AROSAppleKernelMapped(const void *address, uint32_t size)
{
    return address != NULL && size != 0;
}
void AROSAppleReadTaskName(const char *name, char *to, uint32_t capacity)
{
    snprintf(to, capacity, "%s", name != NULL ? name : "-");
}
int AROSAppleKernelDebugPutDirect(int chr)
{
    if (used < sizeof(out) - 1)
        out[used++] = (char)chr;
    return 1;
}
uintptr_t AROSAppleRuntimeSupervisor(uintptr_t (*callback)(void)) { return callback(); }

static void pump(void *data)
{
    if (calls == 0) {                       /* another CPU meanwhile */
        ++calls;
        AROSAppleKernelRescueStuck();
        --calls;
    }
    if (data != &calls || control->claim != AROS_APPLE_RESCUE_KERNEL)
        ++overlapped;
    ++calls;
}

#define CHECK(what) do { if (!(what)) { ++failures; \
    printf("FAIL line %d: %s\n", __LINE__, #what); } } while (0)

static void said(void)
{
    used = 0;
    memset(out, 0, sizeof(out));
}

int main(void)
{
    int lock = 0;

    topology.count = 3;
    now = 100 * SECOND;

    /* Nobody lent anything: a halt returns to the old silent end. */
    halt_turns = 5;
    AROSAppleKernelRescueHalt();
    AROSAppleKernelRescueTick();
    CHECK(halt_turns == 5 && calls == 0 && used == 0);

    /* A service at work is left alone, by all three. */
    control->data = &calls;
    control->beat = now;
    control->pump = pump;
    AROSAppleKernelRescueTick();
    AROSAppleKernelRescueStuck();
    halt_turns = 3;
    AROSAppleKernelRescueHalt();
    CHECK(calls == 0 && used == 0);

    /* The two sides never hold the claim together. */
    CHECK(AROSAppleRescueServiceEnter(control, now) == 1);
    CHECK(AROSAppleRescueServiceEnter(control, now) == 0);
    AROSAppleRescueServiceLeave(control);
    CHECK(control->claim == AROS_APPLE_RESCUE_FREE);
    control->claim = AROS_APPLE_RESCUE_KERNEL;
    CHECK(AROSAppleRescueServiceEnter(control, now) == 0);
    AROSAppleRescueServiceLeave(control);
    CHECK(control->claim == AROS_APPLE_RESCUE_KERNEL);
    control->claim = AROS_APPLE_RESCUE_FREE;
    now += 60 * SECOND;

    /* Silent for 15 s on a live machine: one report, then turns. */
    said();
    AROSAppleKernelRescueTick();
    CHECK(calls == 1 && strstr(out, "[KI] RESCUE by CPU 0x0, the log service is silent") != NULL);
    CHECK(strstr(out, "[KI] cpu 0x1 idle, last ") != NULL && strstr(out, " Chromium masks 0x1/0x0") != NULL);
    CHECK(strstr(out, "[KI] cpu 0x2 0x0 - ") != NULL);
    CHECK(strstr(out, "[KI] page map lock: cpu 0x2 since 0x5b8d80 us at 0x1230 waits for the stop of cpus 0x20\n") != NULL);
    page_map_owned = 0;
    said();
    AROSAppleKernelRescueTick();
    CHECK(calls == 2 && used == 0);

    /* It comes back: silent again later is a new report. */
    CHECK(AROSAppleRescueServiceEnter(control, now) == 1);
    AROSAppleRescueServiceLeave(control);
    AROSAppleKernelRescueTick();
    CHECK(calls == 2);
    now += 16 * SECOND;
    AROSAppleKernelRescueTick();
    CHECK(calls == 3 && used != 0);

    /* A beat written by a CPU whose counter reads later is not silence. */
    control->beat = now + SECOND;
    AROSAppleKernelRescueStuck();
    CHECK(calls == 3);

    /* A halt waits for the service to stop, then turns for good. */
    control->beat = now;
    halt_turns = 4 * 2000;
    calls_at = calls;
    AROSAppleKernelRescueHalt();
    CHECK(calls - calls_at > 1500 && calls - calls_at < 2500);

    /* A lock: nothing for 5 s, then once which lock, and turns. */
    said();
    current = 2;
    control->beat = now;
    calls_at = calls;
    AROSAppleKernelLockWait(&lock, main);
    now += 4 * SECOND;
    AROSAppleKernelLockWait(&lock, main);
    CHECK(used == 0);
    now += 2 * SECOND;
    AROSAppleKernelLockWait(&lock, main);
    CHECK(strstr(out, " waits 0x6 s for 0x") != NULL && calls == calls_at + 1);
    said();
    AROSAppleKernelLockWait(&lock, main);
    CHECK(used == 0 && calls == calls_at + 2);
    AROSAppleKernelLockWait(NULL, NULL);
    AROSAppleKernelRescueReport();
    CHECK(strstr(out, "waits") == NULL);

    /* Stopped inside its own turn. The timer never takes that claim; a CPU
     * that halted does, and keeps it: the service must find it gone. */
    CHECK(AROSAppleRescueServiceEnter(control, now) == 1);
    now += 20 * SECOND;
    calls_at = calls;
    AROSAppleKernelRescueTick();
    CHECK(calls == calls_at && control->claim == AROS_APPLE_RESCUE_SERVICE);
    AROSAppleKernelRescueStuck();
    CHECK(calls == calls_at + 1 && control->claim == AROS_APPLE_RESCUE_KERNEL);
    AROSAppleRescueServiceLeave(control);
    control->beat = now;
    CHECK(AROSAppleRescueServiceEnter(control, now) == 0);
    CHECK(control->claim == AROS_APPLE_RESCUE_KERNEL);
    AROSAppleKernelRescueStuck();
    CHECK(calls == calls_at + 2 && control->claim == AROS_APPLE_RESCUE_KERNEL);

    CHECK(overlapped == 0);
    printf("rescue_host result=%s calls=%d\n", failures ? "FAIL" : "PASS", calls);
    return failures != 0;
}
