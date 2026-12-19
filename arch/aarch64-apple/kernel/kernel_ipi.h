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
#endif
