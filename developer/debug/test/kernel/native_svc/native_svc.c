/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Native EL0 service extension. Build for the AArch64 VM with
 * -mgeneral-regs-only so the callback does not use SIMD in trap context.
 */
#include <proto/exec.h>
#include <proto/kernel.h>
#include <aros/aarch64/cpucontext.h>
#include <stdint.h>
#include <stdio.h>

extern uint64_t ask(void);
extern const char after_ask[];
__asm__(".text\n"
        ".balign 4\n"
        "ask:\n"
        "mov x0, #0\n"
        "svc #0x4c54\n"
        "after_ask:\n"
        "ret\n");

static int answer(struct ExceptionContext *ctx, void *data, void *unused)
{
    volatile int *claim = data;
    (void)unused;
    if (ctx->pc != (uintptr_t)after_ask)
        return 0;
    ctx->x[0] = 42;
    return *claim;
}

int main(void)
{
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    volatile int claim = 0;
    if (!KernelBase || ask() != UINT64_MAX)
        return 20;
    APTR hook = KrnAddExceptionHandler(0, answer, (void *)&claim, NULL);
    if (!hook)
        return 20;
    uint64_t declined = ask();
    claim = 1;
    uint64_t accepted = ask();
    KrnRemExceptionHandler(hook);
    if (declined != UINT64_MAX || accepted != 42 || ask() != UINT64_MAX)
        return 20;
    puts("NATIVE SVC PASS");
    return 0;
}
