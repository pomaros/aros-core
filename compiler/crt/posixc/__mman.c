/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 *
 * Private mappings. The fd namespace owns the address ranges, including
 * after the mapping fd closes. Never change arbitrary addresses in AROS's
 * common address space. A protection boundary costs one record, regardless
 * of the number of uncommitted pages behind it.
 */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "__mman_platform.h"

#define PAGE_MASK ((uintptr_t)4095)
#define RW (PROT_READ | PROT_WRITE)
typedef struct __posixc_map {
    struct __posixc_map *next;
    uintptr_t start, end;
    int prot, anonymous, backed;
} Map;
typedef struct __fd_namespace Space;

static int fail(int error)
{
    errno = error;
    return -1;
}

static int range(uintptr_t start, size_t length, uintptr_t *end)
{
    if (!length || (start & PAGE_MASK) || length > UINTPTR_MAX - PAGE_MASK - start)
        return EINVAL;
    *end = (start + length + PAGE_MASK) & ~PAGE_MASK;
    return 0;
}

static int permissions(int prot)
{
    if (prot & ~(RW | PROT_EXEC)) return EINVAL;
    return (prot & PROT_WRITE) && (prot & PROT_EXEC) ? EACCES : 0;
}

/* Mode zero returns physical pages to the system. Keep private bytes on
 * ordinary PROT_NONE transitions by removing user access instead. */
static unsigned mode(int prot, int backed)
{
    if (!prot) return backed ? MAP_Readable | MAP_Supervisor : 0;
    return MAP_Readable | ((prot & PROT_WRITE) ? MAP_Writable : 0)
        | ((prot & PROT_EXEC) ? MAP_Executable : 0);
}

static int change(KRN_PageProtect op, uintptr_t start, uintptr_t end, unsigned flags)
{
    while (start < end) {
        uintptr_t count = end - start;
        if (count > (UINT32_MAX & ~PAGE_MASK)) count = UINT32_MAX & ~PAGE_MASK;
        if (!op((void *)start, count, flags)) return ENOMEM;
        start += count;
    }
    return 0;
}

static Map **lookup(Space *space, uintptr_t start)
{
    Map **p = &space->maps;
    while (*p && (*p)->end <= start) p = &(*p)->next;
    return p;
}

static int covers(Map *m, uintptr_t start, uintptr_t end)
{
    for (; m && m->start <= start; m = m->next) {
        if (m->end >= end) return 1;
        start = m->end;
    }
    return 0;
}

static int split(Space *space, uintptr_t at)
{
    Map *m = *lookup(space, at), *tail;
    if (!m || m->start >= at) return 0;
    tail = AllocVec(sizeof(*tail), MEMF_PUBLIC);
    if (!tail) return ENOMEM;
    *tail = *m;
    tail->start = m->end = at;
    m->next = tail;
    return 0;
}

static void merge(Space *space)
{
    Map *m = space->maps;
    while (m && m->next) {
        Map *n = m->next;
        if (m->end == n->start && m->prot == n->prot &&
            m->anonymous == n->anonymous && m->backed == n->backed) {
            m->end = n->end;
            m->next = n->next;
            FreeVec(n);
        } else m = n;
    }
}

/* Reserve room for other Exec users. Count only new physical backing,
 * never the address space of a large guard or a permission-only change. */
static int fits(size_t bytes)
{
    return !bytes || bytes <= AvailMem(MEMF_PUBLIC) / 2;
}

enum action { PROTECT, REPLACE_ANON, REPLACE_FILE, DISCARD, REMOVE, CHECK };

static int edit(Space *space, uintptr_t start, uintptr_t end, enum action action,
    int prot, const void *source)
{
    KRN_PageProtect op = page_operation();
    Map **link, *first, *m;
    int error = 0;
    size_t needed = 0, saved = 0;
    unsigned char *backup = NULL;
    int copied = 0;
    int replace = action == REPLACE_FILE || (action == REPLACE_ANON && prot);

    if (!op || !space) return ENOSYS;
    ObtainSemaphore(&space->map_guard);
    first = *lookup(space, start);
    if (action != REMOVE && !covers(first, start, end)) {
        error = action == REPLACE_FILE || action == REPLACE_ANON ? EINVAL : ENOMEM;
        goto out;
    }
    if (action == CHECK) goto out;
    if ((error = split(space, start)) || (error = split(space, end))) goto out;
    link = lookup(space, start);
    first = *link;
    if (action == REMOVE) {
        while ((m = *link) && m->start < end) {
            *link = m->next;
            release_pages((void *)m->start, m->end - m->start);
            FreeVec(m);
        }
        goto out;
    }
    for (m = first; m && m->start < end; m = m->next) {
        if (action == DISCARD && !m->anonymous) {
            error = EINVAL;
            goto out;
        }
        if (!m->backed && (prot || action == REPLACE_FILE))
            needed += m->end - m->start;
        if (replace && prot != RW && m->backed)
            saved += m->end - m->start;
    }
    if (!fits(needed + saved)) {
        error = ENOMEM;
        goto out;
    }

    /* Obtain all writable backing before overwriting a fixed range.
     * Keep the original extents until the last kernel operation succeeds. */
    if (replace) {
        size_t used = 0;
        if (saved && !(backup = AllocVec(saved, MEMF_PUBLIC))) {
            error = ENOMEM;
            goto out;
        }
        error = change(op, start, end, mode(RW, 1));
        if (error) goto rollback;
        if (backup) {
            for (m = first; m && m->start < end; m = m->next) {
                if (!m->backed) continue;
                memcpy(backup + used, (void *)m->start, m->end - m->start);
                used += m->end - m->start;
            }
        }
        if (source) memcpy((void *)start, source, end - start);
        else memset((void *)start, 0, end - start);
        copied = 1;
    }
    for (m = first; m && m->start < end; m = m->next) {
        int keep = action == REPLACE_FILE || (action == PROTECT && m->backed);
        if (replace && prot == RW) break;
        if (action == DISCARD) {
            if (!m->backed) continue;
            error = change(op, m->start, m->end, mode(RW, 1));
            if (error) goto rollback;
            memset((void *)m->start, 0, m->end - m->start);
            error = change(op, m->start, m->end, mode(m->prot, 1));
        } else if (prot || keep || m->backed) {
            error = change(op, m->start, m->end, mode(prot, keep));
        }
        if (error) goto rollback;
    }
    if (action != DISCARD) {
        for (m = first; m && m->start < end; m = m->next) {
            m->prot = prot;
            if (action != PROTECT) m->anonymous = action == REPLACE_ANON;
            m->backed = prot || !m->anonymous || (action == PROTECT && m->backed);
        }
    }
    goto out;
rollback:
    /* Restore overwritten bytes if the final protection failed. An
     * initial RW failure happens before the snapshot is populated. */
    if (backup && copied && !change(op, start, end, mode(RW, 1))) {
        size_t used = 0;
        for (m = first; m && m->start < end; m = m->next) {
            if (!m->backed) continue;
            memcpy((void *)m->start, backup + used, m->end - m->start);
            used += m->end - m->start;
        }
    }
    /* A failed commit may already have populated part of the range. */
    for (m = first; m && m->start < end; m = m->next)
        change(op, m->start, m->end, mode(m->prot, m->backed));
out:
    if (backup) FreeVec(backup);
    merge(space);
    ReleaseSemaphore(&space->map_guard);
    return error;
}

void __posixc_mman_release_namespace(Space *space)
{
    Map *m;
    while ((m = space->maps)) {
        space->maps = m->next;
        release_pages((void *)m->start, m->end - m->start);
        FreeVec(m);
    }
}

static void *map_private(void *address, size_t length, int prot, int flags,
    int fd, int64_t offset)
{
    int anon = flags & MAP_ANONYMOUS, fixed = flags & MAP_FIXED;
    uintptr_t start = fixed ? (uintptr_t)address : 0, end;
    KRN_PageProtect op;
    Space *space;
    Map *m, **link;
    void *base = NULL;
    int error = range(start, length, &end);
    size_t size;

    if (error || (offset < 0) || (offset & PAGE_MASK) ||
        (flags & ~(MAP_PRIVATE | MAP_SHARED | MAP_FIXED | MAP_ANONYMOUS | MAP_NORESERVE)) ||
        !!(flags & MAP_PRIVATE) == !!(flags & MAP_SHARED)) {
        error = EINVAL;
        goto failed;
    }
    if (flags & MAP_SHARED) {
        error = ENOTSUP;
        goto failed;
    }
    if ((error = permissions(prot))) goto failed;
    if (!anon && length > (uint64_t)(INT64_MAX - offset)) {
        error = EOVERFLOW;
        goto failed;
    }
    op = page_operation();
    space = __fd_namespace_current();
    if (!op || !space) {
        error = ENOSYS;
        goto failed;
    }
    size = end - start;
    if (fixed && anon) {
        error = edit(space, start, end, REPLACE_ANON, prot, NULL);
        if (error) goto failed;
        return address;
    }
    if ((anon && !prot) || fits(size)) base = reserve_pages(size);
    if (!base) {
        error = ENOMEM;
        goto failed;
    }
    start = (uintptr_t)base;
    if (!anon) {
        error = change(op, start, start + size, mode(RW, 1));
        if (!error) error = snapshot(fd, base, length, offset);
        if (error) goto release;
        if (fixed) {
            error = edit(space, (uintptr_t)address, end, REPLACE_FILE, prot, base);
            release_pages(base, size);
            if (error) goto failed;
            return address;
        }
    }
    if (anon ? prot != PROT_NONE : prot != RW) {
        error = change(op, start, start + size, mode(prot, 1));
        if (error) goto release;
    }
    m = AllocVec(sizeof(*m), MEMF_PUBLIC);
    if (!m) {
        error = ENOMEM;
        goto release;
    }
    ObtainSemaphore(&space->map_guard);
    link = lookup(space, start);
    *m = (Map){*link, start, start + size, prot, !!anon, !anon || prot};
    *link = m;
    ReleaseSemaphore(&space->map_guard);
    return base;
release:
    release_pages(base, size);
failed:
    errno = error;
    return MAP_FAILED;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
    return map_private(addr, len, prot, flags, fd, offset);
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, __off64_t offset)
{
    return map_private(addr, len, prot, flags, fd, offset);
}

static int apply(const void *addr, size_t len, enum action action, int prot)
{
    uintptr_t end;
    int error = range((uintptr_t)addr, len, &end);
    if (!error) error = permissions(prot);
    if (!error) error = edit(__fd_namespace_current(), (uintptr_t)addr, end,
        action, prot, NULL);
    return error ? fail(error) : 0;
}

int mprotect(void *addr, size_t len, int prot)
{
    return apply(addr, len, PROTECT, prot);
}

int munmap(void *addr, size_t len)
{
    return apply(addr, len, REMOVE, 0);
}

/* Private snapshots have no dirty data to publish to DOS. */
int msync(void *addr, size_t len, int flags)
{
    if ((flags & ~(MS_SYNC | MS_ASYNC | MS_INVALIDATE)) ||
        ((flags & MS_SYNC) && (flags & MS_ASYNC))) return fail(EINVAL);
    return apply(addr, len, CHECK, 0);
}

int madvise(void *addr, size_t len, int advice)
{
    if (advice == MADV_DONTNEED || advice == MADV_FREE)
        return apply(addr, len, DISCARD, 0);
    if (advice < MADV_NORMAL || advice > MADV_WILLNEED) return fail(EINVAL);
    return apply(addr, len, CHECK, 0);
}

int posix_madvise(void *addr, size_t len, int advice)
{
    int saved = errno, error;
    if (advice < POSIX_MADV_NORMAL || advice > POSIX_MADV_DONTNEED) return EINVAL;
    error = apply(addr, len, CHECK, 0) ? errno : 0;
    errno = saved;
    return error;
}

/* Accessible pages are already pinned. A reservation without backing
 * remains inaccessible until mprotect grants access. */
int mlock(const void *addr, size_t len)
{
    return apply(addr, len, CHECK, 0);
}

int munlock(const void *addr, size_t len)
{
    return apply(addr, len, CHECK, 0);
}

int mlockall(int flags)
{
    if (!flags || (flags & ~(MCL_CURRENT | MCL_FUTURE))) return fail(EINVAL);
    return 0;
}

int munlockall(void)
{
    return 0;
}
