/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1
 * Desc: Private resource-side accesses to FDT-authorized device windows.
 */
#ifndef AROS_APPLE_MMIO_H
#define AROS_APPLE_MMIO_H
#include <stdint.h>
#include <aros/apple/runtime.h>
_Static_assert(sizeof(uintptr_t) == 8, "Apple supervisor accesses require a 64-bit return value");

/* The request lives on its caller's stack: tasks on several CPUs may be in
 * here at the same time, with or without a common lock.
 * Callers validate mapped ranges and power ownership before entering here.
 * No resource lock, allocation or delay runs inside the supervisor callback. */
struct apple_mmio_request {
    uint64_t address, value;
    uint32_t width, write, length;
    volatile uint8_t *destination;
    const volatile uint8_t *source;
};

static uintptr_t apple_mmio_supervised(void *argument)
{
    const struct apple_mmio_request *request = argument;
    uint64_t value = 0;
    __asm__ volatile("dsb osh" ::: "memory");
    if (!request->width) {
        for (uint32_t i = 0; i < request->length; ++i)
            request->destination[i] = request->source[i];
    } else if (request->write) {
        if (request->width == 4)
            *(volatile uint32_t *)(uintptr_t)request->address = request->value;
        else
            *(volatile uint64_t *)(uintptr_t)request->address = request->value;
    } else if (request->width == 4) {
        value = *(const volatile uint32_t *)(uintptr_t)request->address;
    } else {
        value = *(const volatile uint64_t *)(uintptr_t)request->address;
    }
    __asm__ volatile("dsb osh" ::: "memory");
    return value;
}

static inline uint64_t apple_mmio_read(uint64_t address, uint32_t width)
{
    struct apple_mmio_request request = { .address = address, .width = width };
    return AROSAppleSupervisorWith(apple_mmio_supervised, &request);
}
static inline void apple_mmio_write(uint64_t address, uint32_t width, uint64_t value)
{
    struct apple_mmio_request request = {
        .address = address, .width = width, .write = 1, .value = value };
    (void)AROSAppleSupervisorWith(apple_mmio_supervised, &request);
}
static inline uint32_t AROSAppleMMIORead32(uint64_t address)
{
    return (uint32_t)apple_mmio_read(address, 4);
}
static inline uint64_t AROSAppleMMIORead64(uint64_t address)
{
    return apple_mmio_read(address, 8);
}
static inline void AROSAppleMMIOWrite32(uint64_t address, uint32_t value)
{
    apple_mmio_write(address, 4, value);
}
static inline void AROSAppleMMIOWrite64(uint64_t address, uint64_t value)
{
    apple_mmio_write(address, 8, value);
}
static inline void AROSAppleMMIOCopy(void *destination, const void *source, uint32_t length)
{
    /* Bound each interrupt-masked copy to 256 bytes. */
    volatile uint8_t *out = destination;
    const volatile uint8_t *in = source;
    while (length) {
        uint32_t chunk = length > 256 ? 256 : length;
        struct apple_mmio_request request = {
            .length = chunk, .destination = out, .source = in };
        (void)AROSAppleSupervisorWith(apple_mmio_supervised, &request);
        out += chunk; in += chunk; length -= chunk;
    }
}
#endif
