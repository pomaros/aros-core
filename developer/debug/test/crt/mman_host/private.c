/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 * cc -I. -std=c11 -fsanitize=address,undefined private.c -o private && ./private
 *
 * Simulate 4 KiB kernel pages even on hosts with a larger granule.
 * A failed kernel commit can leave a prefix populated.
 */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>

#define POSIXC_MMAN_PLATFORM_H
typedef int64_t __off64_t;
#include "../../../../../compiler/crt/posixc/include/aros/posixc/sys/mman.h"

#define MEMF_PUBLIC 1
#define MAP_Readable 1
#define MAP_Writable 2
#define MAP_Executable 4
#define MAP_Supervisor 8
#define P 4096
#define N 32
static _Alignas(P) unsigned char memory[P * N];
static int live[N], modes[N], locked, fail_after, allocations, fail_alloc;
static struct __fd_namespace {
    struct __posixc_map *maps;
    int map_guard;
} spaces[2], *current = spaces;

static void ObtainSemaphore(int *p) { assert(!locked++); *p = 1; }
static void ReleaseSemaphore(int *p) { assert(locked-- == 1); *p = 0; }
static struct __fd_namespace *__fd_namespace_current(void) { return current; }
static void *AllocVec(size_t len, int flags)
{
    (void)flags;
    if (fail_alloc && !--fail_alloc) return NULL;
    ++allocations;
    return malloc(len);
}
static void FreeVec(void *p) { --allocations; free(p); }
static size_t AvailMem(int flags) { (void)flags; return sizeof(memory) * 2; }
static void *reserve_pages(size_t size)
{
    size_t i, n = 0;
    for (i = 0; i < N; ++i) {
        if (live[i]) n = 0;
        else if (++n == size / P) {
            size_t base = i + 1 - n;
            while (n) live[base + --n] = 1;
            return memory + P * base;
        }
    }
    return NULL;
}
static void release_pages(void *addr, size_t size)
{
    size_t i = ((unsigned char *)addr - memory) / P;
    for (; size; size -= P, ++i) {
        assert(i < N && live[i]);
        live[i] = modes[i] = 0;
    }
}
typedef int (*KRN_PageProtect)(void *, uint32_t, uint32_t);
static int set_mode(void *addr, uint32_t size, uint32_t mode)
{
    size_t i = ((unsigned char *)addr - memory) / P;
    for (; size; size -= P, ++i) {
        assert(i < N && live[i]);
        if (fail_after && !--fail_after) return 0;
        if (!modes[i]) memset(memory + P * i, 0, P);
        modes[i] = mode;
    }
    return 1;
}
static KRN_PageProtect page_operation(void) { return set_mode; }
static int snapshot(int fd, void *data, size_t size, int64_t offset)
{
    assert(!locked);
    if (fd != 5) return EBADF;
    memset(data, offset ? 2 : 1, size);
    return 0;
}

/* Avoid interposing on the host C runtime. */
#define mmap test_map
#define mmap64 test_map64
#define munmap test_unmap
#define mprotect test_protect
#define msync test_sync
#define madvise test_advise
#define posix_madvise test_posix_advise
#define mlock test_lock
#define munlock test_unlock
#define mlockall test_lockall
#define munlockall test_unlockall
#include "../../../../../compiler/crt/posixc/__mman.c"

int main(void)
{
    const int flags = MAP_PRIVATE | MAP_ANON;
    unsigned char *p = mmap(NULL, P * 8, PROT_NONE, flags, -1, 0);
    assert(p == memory && !modes[0] && allocations == 1);
    fail_alloc = 2;
    assert(mprotect(p + P, P, RW) == -1 && errno == ENOMEM && allocations == 1);
    fail_after = 3;
    assert(mprotect(p + P, P * 4, RW) == -1 && errno == ENOMEM);
    assert(!modes[1] && !modes[2] && !modes[3] && allocations == 1);
    assert(!mprotect(p + P, P * 2, RW));
    p[P] = 42;
    assert(!mprotect(p, P * 3, 0) && !modes[0] && modes[1] == 9);
    assert(!mprotect(p, P * 3, RW) && p[P] == 42);
    assert(mmap(p + P, P, RW, MAP_FIXED | MAP_PRIVATE, -1, 0) == MAP_FAILED);
    assert(errno == EBADF && p[P] == 42);
    fail_after = 2;
    assert(mmap(p + P, P, PROT_READ, MAP_FIXED | flags, -1, 0) == MAP_FAILED);
    assert(errno == ENOMEM && p[P] == 42 && modes[1] == 3 && allocations == 2);
    assert(mmap(p + P, P, PROT_NONE, MAP_FIXED | flags, -1, 0) == p + P);
    assert(!modes[1] && !mprotect(p + P, P, RW) && !p[P]);
    current = spaces + 1;
    assert(mprotect(p, P, RW) < 0 && errno == ENOMEM);
    assert(mmap(p, P, RW, MAP_FIXED | flags, -1, 0) == MAP_FAILED && errno == EINVAL);
    assert(!munmap(p, P) && live[0]);
    current = spaces;
    assert(!munmap(p + P, P) && !live[1]);
    assert(mprotect(p, 3 * P, 0) < 0 && errno == ENOMEM && modes[0] == 3);
    assert(mmap(p, P, PROT_READ, MAP_PRIVATE | MAP_FIXED, 5, P) == p && *p == 2);
    assert(!munmap(p, 5 * P));
    __posixc_mman_release_namespace(current);
    for (int i = 0; i < N; ++i) assert(!live[i]);
    assert(!allocations && !locked);
    puts("private mappings host PASS");
}
