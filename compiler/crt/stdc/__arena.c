/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Desc: small block allocator behind malloc().

    A pool finds a block by walking its puddles and then the free chunks of a
    puddle, under one semaphore for the whole program. That is fine for the
    few blocks of a command, not for a program with a million of them or with
    many threads. Such a program gets arenas:

    - A page holds blocks of one size class, so that both malloc() and free()
      only push or pop the head of a list. Pages come from the program's pool:
      they die with it, and an empty one goes back to it.
    - There are several arenas. A task keeps to one, its home, and moves on to
      the next when it finds that one taken: two busy tasks soon part.
      Nobody ever waits for an arena: malloc() goes to the next one when it is
      taken, and to the pool when all are. free() leaves the block of another
      task's arena, or of one that is taken, on a list that the next owner of
      the arena empties. So a task that is preempted inside an arena holds up
      no other task, whatever their priorities.
*/

#include "__stdc_intbase.h"
#include "__arena.h"

#ifdef STDC_ARENAS

#include <exec/alerts.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdint.h>
#include <string.h>

#define ARENAS          16      /* power of two */
#define HOMES           256     /* power of two */
#define ARENA_THRESHOLD 1024    /* blocks a program takes from the pool first */

/* 16, 32 ... 256, then four classes per doubling up to MEDIUM_MAX */
#define GRANULE         16
#define LINEAR_MAX      256
#define LINEAR_CLASSES  (LINEAR_MAX / GRANULE)
#define SMALL_MAX       16384
#define MEDIUM_MAX      131072
#define CLASSES         (LINEAR_CLASSES + 9 * 4)

/* A little less than a power of two leaves room for the pool's own headers */
#define SMALL_PAGE      (131072 - 256)
#define MEDIUM_PAGE     (1048576 - 256)
#define SPARE_PAGES     8       /* empty small pages an arena keeps */
#define REMOTE_MAX      64      /* foreign blocks before one freeing them sorts them in */

#define FREED_SIZE      ((size_t)0x46524545)    /* "FREE", in place of the size */

struct block
{
    size_t        size;
    struct page  *page;
    struct block *next;         /* only while the block is free */
};

struct page
{
    struct page  *next, *prev;
    struct arena *arena;
    struct block *free;         /* blocks given back */
    UBYTE        *fresh, *end;  /* blocks never given out yet */
    ULONG         blocksize;
    ULONG         bytes;
    ULONG         used;
    UWORD         class;
    BOOL          listed;       /* in arena->avail */
};

#define PAGE_HEADER ((sizeof(struct page) + GRANULE - 1) & ~(size_t)(GRANULE - 1))

struct arena
{
    ULONG         taken;
    ULONG         index;
    struct arenas *all;
    APTR          pool;
    struct page  *avail[CLASSES];       /* pages with room */
    struct page  *spare;
    ULONG         spares;

    /* Blocks freed by others: on a cache line of its own, as they only touch
       this one. The count is a hint, updated without care for races. */
    struct block *remote __attribute__((aligned(128)));
    ULONG         remotes;
} __attribute__((aligned(128)));

struct arenas
{
    struct arena  arena[ARENAS];
    UBYTE         home[HOMES];          /* by task address */
    APTR          memory;               /* as allocated, before alignment */
};

static inline BOOL arena_try(struct arena *a)
{
    return __atomic_load_n(&a->taken, __ATOMIC_RELAXED) == 0
        && __atomic_exchange_n(&a->taken, 1, __ATOMIC_ACQUIRE) == 0;
}

static inline void arena_leave(struct arena *a)
{
    __atomic_store_n(&a->taken, 0, __ATOMIC_RELEASE);
}

static inline unsigned int class_of(size_t total)
{
    unsigned int shift;

    if (total <= LINEAR_MAX)
        return (total - 1) / GRANULE;

    /* total - 1 is in [256 << n, 512 << n): its next two bits are the class */
    shift = 31 - __builtin_clz((unsigned int)(total - 1));
    return LINEAR_CLASSES + (shift - 8) * 4 + (((total - 1) >> (shift - 2)) & 3);
}

static inline ULONG class_size(unsigned int class)
{
    unsigned int shift;

    if (class < LINEAR_CLASSES)
        return (class + 1) * GRANULE;

    class -= LINEAR_CLASSES;
    shift = class / 4 + 8;
    return (1u << shift) + ((class & 3) + 1) * (1u << (shift - 2));
}

static void page_list(struct arena *a, struct page *p)
{
    p->prev = NULL;
    p->next = a->avail[p->class];
    if (p->next)
        p->next->prev = p;
    a->avail[p->class] = p;
    p->listed = TRUE;
}

static void page_unlist(struct arena *a, struct page *p)
{
    if (p->prev)
        p->prev->next = p->next;
    else
        a->avail[p->class] = p->next;
    if (p->next)
        p->next->prev = p->prev;
    p->listed = FALSE;
}

static struct page *page_new(struct arena *a, unsigned int class)
{
    ULONG blocksize = class_size(class);
    ULONG bytes = blocksize <= SMALL_MAX ? SMALL_PAGE : MEDIUM_PAGE;
    struct page *p;

    if (bytes == SMALL_PAGE && a->spare)
    {
        p = a->spare;
        a->spare = p->next;
        a->spares--;
    }
    else
    {
        p = AllocPooled(a->pool, bytes);
        if (!p)
            return NULL;
    }

    p->arena = a;
    p->free = NULL;
    p->fresh = (UBYTE *)p + PAGE_HEADER;
    p->end = (UBYTE *)p + bytes;
    p->blocksize = blocksize;
    p->bytes = bytes;
    p->used = 0;
    p->class = class;
    page_list(a, p);

    return p;
}

/* The arena is ours. */
static void block_free(struct arena *a, struct block *b)
{
    struct page *p = b->page;

    b->next = p->free;
    p->free = b;
    p->used--;

    if (!p->listed)
        page_list(a, p);

    /* The last page of a class stays, or one block taken and given back in a
       loop would cost a page each time. */
    if (p->used == 0 && (p->next || p->prev))
    {
        page_unlist(a, p);
        if (p->bytes == SMALL_PAGE && a->spares < SPARE_PAGES)
        {
            p->next = a->spare;
            a->spare = p;
            a->spares++;
        }
        else
            FreePooled(a->pool, p, p->bytes);
    }
}

static void arena_collect(struct arena *a)
{
    struct block *b, *next;

    if (__atomic_load_n(&a->remote, __ATOMIC_RELAXED) == NULL)
        return;

    __atomic_store_n(&a->remotes, 0, __ATOMIC_RELAXED);
    for (b = __atomic_exchange_n(&a->remote, NULL, __ATOMIC_ACQUIRE); b; b = next)
    {
        next = b->next;
        block_free(a, b);
    }
}

/* Where the calling task's home is kept. Tasks that share an entry are only
   slower; the entry is a hint and needs no care for races. */
static inline UBYTE *arena_home(struct arenas *as)
{
    return &as->home[(((uint32_t)((IPTR)FindTask(NULL) >> 5) * 2654435769u) >> 16)
                     & (HOMES - 1)];
}

static struct arenas *arenas_new(struct __stdc_memctx *ctx)
{
    struct arenas *as, *expected = NULL;
    size_t bytes = sizeof(struct arenas) + __alignof__(struct arena);
    APTR memory;
    int i;

    memory = AllocPooled(ctx->pool, bytes);
    if (!memory)
        return NULL;

    as = (struct arenas *)(((IPTR)memory + __alignof__(struct arena) - 1)
                           & ~(IPTR)(__alignof__(struct arena) - 1));
    memset(as, 0, sizeof(*as));
    as->memory = memory;
    for (i = 0; i < HOMES; i++)
        as->home[i] = i & (ARENAS - 1);
    for (i = 0; i < ARENAS; i++)
    {
        as->arena[i].index = i;
        as->arena[i].all = as;
        as->arena[i].pool = ctx->pool;
    }

    if (!__atomic_compare_exchange_n(&ctx->arenas, &expected, as, FALSE,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    {
        FreePooled(ctx->pool, memory, bytes);
        as = expected;
    }
    return as;
}

void *__arena_alloc(struct __stdc_memctx *ctx, size_t total)
{
    struct arenas *as;
    unsigned int class, first, i;
    UBYTE *home;

    if (total > MEDIUM_MAX)
        return NULL;

    as = __atomic_load_n(&ctx->arenas, __ATOMIC_ACQUIRE);
    if (!as)
    {
        if (__atomic_add_fetch(&ctx->blocks, 1, __ATOMIC_RELAXED) < ARENA_THRESHOLD)
            return NULL;
        as = arenas_new(ctx);
        if (!as)
            return NULL;
    }

    /* A free block also holds a link */
    if (total < sizeof(struct block))
        total = sizeof(struct block);
    class = class_of(total);

    home = arena_home(as);
    first = __atomic_load_n(home, __ATOMIC_RELAXED);
    for (i = 0; i < ARENAS; i++)
    {
        struct arena *a = &as->arena[(first + i) & (ARENAS - 1)];
        struct page *p;
        struct block *b;

        if (!arena_try(a))
            continue;
        if (i)
            __atomic_store_n(home, a->index, __ATOMIC_RELAXED);
        arena_collect(a);

        p = a->avail[class];
        if (!p && !(p = page_new(a, class)))
        {
            arena_leave(a);
            return NULL;
        }

        if ((b = p->free) != NULL)
            p->free = b->next;
        else
        {
            b = (struct block *)p->fresh;
            p->fresh += p->blocksize;
        }
        p->used++;
        if (!p->free && p->fresh + p->blocksize > p->end)
            page_unlist(a, p);
        b->page = p;

        arena_leave(a);
        return b;
    }

    return NULL;
}

void __arena_free(void *mem)
{
    struct block *b = mem, *head;
    struct arena *a = b->page->arena;
    ULONG remotes;

    if (__atomic_exchange_n(&b->size, FREED_SIZE, __ATOMIC_RELAXED) == FREED_SIZE)
    {
        Alert(AN_FreeTwice);
        return;
    }

    if (a->index == __atomic_load_n(arena_home(a->all), __ATOMIC_RELAXED) && arena_try(a))
    {
        arena_collect(a);
        block_free(a, b);
        arena_leave(a);
        return;
    }

    head = __atomic_load_n(&a->remote, __ATOMIC_RELAXED);
    do
        b->next = head;
    while (!__atomic_compare_exchange_n(&a->remote, &head, b, TRUE,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED));

    /* The arena's own tasks may never come back for them */
    remotes = __atomic_load_n(&a->remotes, __ATOMIC_RELAXED) + 1;
    __atomic_store_n(&a->remotes, remotes, __ATOMIC_RELAXED);
    if (remotes >= REMOTE_MAX && arena_try(a))
    {
        arena_collect(a);
        arena_leave(a);
    }
}

#endif /* STDC_ARENAS */
