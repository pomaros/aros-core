#ifndef ___ARENA_H
#define ___ARENA_H

/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Small block allocator behind malloc(). See __arena.c.
*/

#include <aros/cpu.h>
#include <stddef.h>

#include "__memalign.h"

/* The prefix of a block holds its size and, behind it, the arena page the
   block lies in; NULL there means that it came from the pool itself. */
#define MALLOC_PAGE(mem)  (((void **)(mem))[1])

/* On m68k memory matters more than the number of blocks */
#if !defined(__mc68000__)
#define STDC_ARENAS
#endif

struct __stdc_memctx;

/* Both sizes include the prefix. NULL: take the block from the pool. */
void *__arena_alloc(struct __stdc_memctx *ctx, size_t total);
void __arena_free(void *mem);

#endif
