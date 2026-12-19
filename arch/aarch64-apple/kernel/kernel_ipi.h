/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1. */
#ifndef APPLE_KERNEL_IPI_H
#define APPLE_KERNEL_IPI_H
#include <stdint.h>
#include "../../aarch64-native/kernel/kernel_ipi.h"
/* Act on the shared requests pending for this CPU, plus the ones given.
 * The IPI handler calls it (smp.c), and so does a path that finds requests
 * without an interrupt (the idle poll's kick, kernel_cpu.c). */
void handle_ipi(uint32_t ipi, uint32_t ipi_data);
/* One asynchronous call in two steps, for a sender that may not wait
 * (rom/kernel/kernel_ipicall.h). The claim is NULL when the CPU is not
 * online or no entry is free; a claim is committed or aborted, once. */
#define KERNEL_IPI_TRY_CLAIM
APTR core_TryClaimCallIPI(int cpu);
void core_CommitCallIPI(APTR claim, int cpu, struct Hook *hook, int nargs, IPTR *args);
void core_AbortCallIPI(APTR claim);
#endif
