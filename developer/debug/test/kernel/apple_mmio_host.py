#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1
"""Run the Apple MMIO helper from several threads at the same time.

The production header is compiled against a supervisor call that only yields
before it runs the callback, as another CPU may. Every thread uses its own
"registers" and widths: no access may use the address, width or value of
another thread's.
"""

from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]

RUNTIME = r'''
#include <sched.h>
#include <stdint.h>
#include <stddef.h>
static inline uintptr_t AROSAppleSupervisorWith(uintptr_t (*callback)(void *), void *argument)
{
    sched_yield();
    return callback(argument);
}
'''
# What the helper used before: kept so the test can also run on an old tree.
EXEC = r'''
#include <sched.h>
#include <stdint.h>
typedef uintptr_t IPTR;
static inline IPTR Supervisor(void *callback)
{
    sched_yield();
    return ((IPTR (*)(void))callback)();
}
'''

TEST = r'''
#include <aros/apple/mmio.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define THREADS 4
#define ROUNDS 50000
static _Alignas(16) struct { uint64_t wide; uint32_t narrow, guard; uint8_t ram[600]; } device[THREADS];
static void check(int ok, const char *what)
{
    if (!ok) { fprintf(stderr, "apple-mmio result=FAIL %s\n", what); _Exit(1); }
}
static void *work(void *p)
{
    unsigned n = (unsigned)(uintptr_t)p;
    uint8_t in[600], out[600];
    for (unsigned i = 0; i < ROUNDS; i++) {
        uint64_t v = (uint64_t)(n + 1) << 56 | i;
        AROSAppleMMIOWrite64((uintptr_t)&device[n].wide, v);
        AROSAppleMMIOWrite32((uintptr_t)&device[n].narrow, (n + 1) << 24 | i);
        check(AROSAppleMMIORead64((uintptr_t)&device[n].wide) == v, "wide");
        check(AROSAppleMMIORead32((uintptr_t)&device[n].narrow) == ((n + 1) << 24 | i), "narrow");
        check(device[n].guard == 0, "width");
        if (i % 50) continue;
        memset(in, (int)(n * 50 + i % 50), sizeof(in));
        AROSAppleMMIOCopy(device[n].ram, in, sizeof(in));
        AROSAppleMMIOCopy(out, device[n].ram, sizeof(out));
        check(!memcmp(in, out, sizeof(in)), "copy");
    }
    return NULL;
}
int main(void)
{
    pthread_t t[THREADS];
    for (uintptr_t i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, work, (void *)i);
    for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    puts("apple-mmio result=PASS callers=independent");
}
'''


def main() -> int:
    header = Path(sys.argv[1]) if len(sys.argv) > 1 else \
        ROOT / "arch/aarch64-apple/include/aros/apple/mmio.h"
    with tempfile.TemporaryDirectory(prefix="apple-mmio.") as temp:
        root = Path(temp)
        (root / "aros/apple").mkdir(parents=True)
        (root / "proto").mkdir()
        (root / "aros/apple/mmio.h").write_bytes(header.read_bytes())
        (root / "aros/apple/runtime.h").write_text(RUNTIME)
        (root / "proto/exec.h").write_text(EXEC)
        (root / "test.c").write_text(TEST)
        for sanitizer in ("address,undefined", "thread"):
            subprocess.run(["/usr/bin/clang", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra",
                            "-Wno-sign-compare", "-Wno-unused-parameter",
                            f"-fsanitize={sanitizer}", "-I", temp, str(root / "test.c"),
                            "-o", str(root / "test")], check=True)
            if subprocess.run([str(root / "test")]).returncode:
                return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
