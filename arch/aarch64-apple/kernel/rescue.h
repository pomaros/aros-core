/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#ifndef AROS_APPLE_KERNEL_RESCUE_H
#define AROS_APPLE_KERNEL_RESCUE_H
#include <stdint.h>
struct AROSAppleKernelRescue;
extern struct AROSAppleKernelRescue AROSAppleKernelRescueControl;
/* A timer interrupt, on any CPU. */
void AROSAppleKernelRescueTick(void);
/* The end of a CPU: returns only when no service lent its function. */
void AROSAppleKernelRescueHalt(void);
/* The end of a CPU whose state cannot be trusted, where nothing else said why. */
_Noreturn void AROSAppleKernelStop(const char *where, unsigned line);
#define AROSAppleKernelStopHere() AROSAppleKernelStop(__func__, __LINE__)
/* After each failed attempt to take lock; lock NULL once it is taken. */
void AROSAppleKernelLockWait(const void *lock, const void *caller);
/* Another wait that has lasted too long and has said so itself. */
void AROSAppleKernelRescueStuck(void);
/* 1 and the wait of that CPU, or 0. */
int AROSAppleKernelLockWaited(unsigned cpu, const void **lock, const void **caller,
    uint64_t *seconds);
/* What every CPU runs, on the log (runtime.c). */
void AROSAppleKernelRescueReport(void);
#endif
