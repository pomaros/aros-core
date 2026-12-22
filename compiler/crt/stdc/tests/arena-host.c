/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Host test of compiler/crt/stdc/__arena.c: threads allocate, pass blocks to
    each other and free them, and check that no block overlaps another. The
    pool is a counted malloc(), so what never comes back is seen.
*/
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "__stdc_intbase.h"
#include "__arena.h"

static atomic_long pool_blocks, pool_calls;
static atomic_int alerts, starve;

void *AllocPooled(void *pool, unsigned long size)
{
    if (atomic_load(&starve)) return NULL;
    atomic_fetch_add(&pool_blocks, 1); atomic_fetch_add(&pool_calls, 1);
    return malloc(size);
}
void FreePooled(void *pool, void *mem, unsigned long size) { atomic_fetch_sub(&pool_blocks, 1); memset(mem, 0xEE, size); free(mem); }
void Alert(unsigned long code) { atomic_fetch_add(&alerts, 1); }
void *FindTask(void *name) { static _Thread_local long self; return &self; }

static struct __stdc_memctx ctx;

/* What malloc.c and free.c do */
static int host;                /* compare with the host's own malloc() */
static void *t_malloc(size_t size)
{
    if (host) return malloc(size);
    unsigned char *mem = __arena_alloc(&ctx, size + MALLOC_HDRSIZE);
    if (!mem) {
        mem = AllocPooled(NULL, size + MALLOC_HDRSIZE);
        if (!mem) return NULL;
        MALLOC_PAGE(mem) = NULL;
    }
    *(size_t *)mem = size;
    return mem + MALLOC_HDRSIZE;
}
static void t_free(void *p)
{
    if (host) { free(p); return; }
    unsigned char *mem = (unsigned char *)p - MALLOC_HDRSIZE;
    if (MALLOC_PAGE(mem)) __arena_free(mem);
    else FreePooled(NULL, mem, *(size_t *)mem + MALLOC_HDRSIZE);
}

#define SLOTS 4096
static _Atomic(uint32_t *) slots[SLOTS];
static long rounds;
static int own;                 /* each thread frees its own blocks */

static size_t pick(uint32_t *r)
{
    *r = *r * 1664525u + 1013904223u;
    uint32_t a = *r >> 8;
    switch (a & 15) {
    case 0: return 1000 + a % 15000;
    case 1: return (a >> 4) % 256 == 0 ? 16000 + a % 200000 : 300;
    default: return 8 + (a >> 4) % 250;
    }
}

/* The first and last words of a block name it; a block that overlaps
   another, or is given out twice, breaks one of them. */
static void fill(uint32_t *p, size_t size, uint32_t tag) { p[0] = tag; p[1] = size; memcpy((char *)p + size - (size >= 12 ? 4 : 0), &tag, size >= 12 ? 4 : 0); }
static void check(uint32_t *p)
{
    size_t size = p[1]; uint32_t tag = p[0];
    if (size >= 12) memcpy(&tag, (char *)p + size - 4, 4);
    if (tag != p[0] || size > 300000) { fprintf(stderr, "damaged block\n"); abort(); }
}

static void *worker(void *arg)
{
    uint32_t r = (uint32_t)(uintptr_t)arg * 7919u + 1;
    for (long i = 0; i < rounds; i++) {
        size_t size = pick(&r);
        uint32_t *p = t_malloc(size), *old;
        assert(p && ((uintptr_t)p & 15) == 0);
        fill(p, size, r);
        old = atomic_exchange(&slots[own ? ((uintptr_t)arg % 8) * (SLOTS / 8) + (r >> 5) % (SLOTS / 8) : (r >> 5) % SLOTS], p);
        if (old) { check(old); t_free(old); }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int threads = argc > 1 ? atoi(argv[1]) : 8, i;
    pthread_t t[64];
    struct timespec a, b;
    void *p, *q;

    rounds = argc > 2 ? atol(argv[2]) : 400000;

    /* Every size gets a block that holds it */
    for (size_t size = 1; size <= 131200; size += size < 4096 ? 1 : 97) {
        unsigned char *m = t_malloc(size), *n = t_malloc(size);
        assert(m && n && m != n && (m + size <= n - MALLOC_HDRSIZE || n + size <= m - MALLOC_HDRSIZE));
        memset(m, 1, size); memset(n, 2, size);
        assert(m[0] == 1 && m[size - 1] == 1);
        t_free(m); t_free(n);
    }
    assert(ctx.arenas);

    host = argc > 3 && strchr(argv[3], 'h');
    own = argc > 3 && strchr(argv[3], 'o');
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (i = 0; i < threads; i++) pthread_create(&t[i], NULL, worker, (void *)(uintptr_t)(i + 1));
    for (i = 0; i < threads; i++) pthread_join(t[i], NULL);
    clock_gettime(CLOCK_MONOTONIC, &b);
    for (i = 0; i < SLOTS; i++) if (slots[i]) { check(slots[i]); t_free(slots[i]); }
    if (host) { printf("host malloc, %d threads%s: %.0f ns per malloc+free\n", threads, own ? ", own blocks" : "", ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / rounds); return 0; }

    /* A second free is reported and changes nothing */
    p = t_malloc(40);
    t_free(p); assert(alerts == 0); t_free(p); assert(alerts == 1);
    p = t_malloc(40); q = t_malloc(40); assert(p != q);
    t_free(p); t_free(q);

    /* No memory: NULL, and work goes on afterwards */
    { void *got[4000]; int n = 0; starve = 1;
      while (n < 4000 && (got[n] = t_malloc(60000)) != NULL) n++;
      assert(n < 4000); starve = 0; p = t_malloc(60000); assert(p); t_free(p);
      while (n) t_free(got[--n]); }

    printf("PASS %d threads, %ld blocks each%s: %.0f ns per malloc+free, pool calls %ld, pool blocks left %ld\n", threads, rounds, own ? ", own" : "",
           ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / rounds, (long)pool_calls, (long)pool_blocks);
    /* What stays: the arena table, one page per class and arena, the spares */
    assert(pool_blocks <= 1 + 16 * (52 + 8));
    return 0;
}
