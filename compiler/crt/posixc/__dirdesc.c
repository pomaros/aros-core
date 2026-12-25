/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Directory streams: readdir() takes the handler's entries in ExAll()
    batches, and in ExNext() steps where ExAll() does not serve.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/exall.h>

#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "__posixc_intbase.h"

#include "__fdesc.h"
#include "__dirdesc.h"
#include "__cwd_runtime.h"
#include "__names.h"

/* ExAll() calls in a row that may promise more entries without giving one
   before the stream gives up on ExAll() */
#define DIR_EMPTY_BATCHES 64

/* The lock of the stream's descriptor, BNULL when it is no longer open */
static BPTR dir_lock(DIR *dir)
{
    fdesc *desc = __getfdesc(dir->fd);

    if (!desc || !(desc->fcb->privflags & _FCB_ISDIR))
        return BNULL;
    return desc->fcb->handle;
}

void __posixc_dir_init(DIR *dir)
{
    BPTR lock = dir_lock(dir);

    dir->pos = 0;
    dir->key = lock ? ((struct FileLock *)BADDR(lock))->fl_Key : 0;
    dir->doupath = __cwd_runtime_base()->doupath;
    dir->utf8 = __cwd_runtime_names_utf8();
    dir->ent.d_name[NAME_MAX] = '\0';
    dir->ent64.d_name[NAME_MAX] = '\0';
    dir->source = __DIR_START;
    dir->noexall = FALSE;
    dir->batched = FALSE;
    dir->taken = 0;
    dir->base = 0;
    dir->resume = __DIR_RESUME_NONE;
    dir->seenlost = FALSE;
    dir->skip = 0;
    dir->seen = NULL;
    dir->seenmax = 0;
    dir->sorted = NULL;
    dir->nsorted = 0;
    dir->ownlock = BNULL;
    dir->scanlock = BNULL;
    dir->eac = NULL;
    dir->pending = FALSE;
    dir->buf = NULL;
    dir->next = NULL;
}

/* "." and ".." are made by readdir() itself for POSIX paths */
static BOOL dir_skipped(const char *name, BOOL doupath)
{
    return doupath && name[0] == '.'
        && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

static unsigned char dir_type(LONG type)
{
    switch (type)
    {
    case ST_FILE:
        return DT_REG;
    case ST_ROOT:
    case ST_USERDIR:
        return DT_DIR;
    case ST_SOFTLINK:
    case ST_LINKFILE:
    case ST_LINKDIR:
        return DT_LNK;
    case ST_PIPEFILE:
        return DT_FIFO;
    default:
        return DT_UNKNOWN;
    }
}

static UQUAD dir_hash(const char *name)
{
    UQUAD hash = 0xcbf29ce484222325ULL;

    while (*name)
    {
        hash ^= (UBYTE)*name++;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

/* Notes the hash of the n-th handler entry passed since the first one */
static void dir_seen_put(DIR *dir, ULONG n, UQUAD hash)
{
    if (dir->seenlost)
        return;
    if (n >= dir->seenmax)
    {
        ULONG max = dir->seenmax ? dir->seenmax * 2 : 64;
        UQUAD *seen = max > n ? realloc(dir->seen, max * sizeof(UQUAD)) : NULL;

        if (!seen)
        {
            dir->seenlost = TRUE;
            return;
        }
        dir->seen = seen;
        dir->seenmax = max;
    }
    dir->seen[n] = hash;
}

static int dir_hash_order(const void *a, const void *b)
{
    UQUAD x = *(const UQUAD *)a, y = *(const UQUAD *)b;

    return x < y ? -1 : x > y;
}

static void dir_resume_none(DIR *dir)
{
    free(dir->sorted);
    dir->sorted = NULL;
    dir->nsorted = 0;
    dir->resume = __DIR_RESUME_NONE;
}

/* Same name in the same directory, same number; never 0, which some
   programs take for a deleted entry. It is not stat()'s st_ino. */
static unsigned long long dir_ino(DIR *dir, const char *name)
{
    UQUAD hash = 0xcbf29ce484222325ULL ^ (UQUAD)dir->key;

    while (*name)
    {
        hash ^= (UBYTE)*name++;
        hash *= 0x100000001b3ULL;
    }
    if (!(ULONG)hash)
        hash |= 1;
    return hash;
}

/* The handler forgets the ExAll() scan; buf keeps its entries */
static void dir_end_scan(DIR *dir, BPTR lock)
{
    if (dir->eac)
    {
        /* A descriptor closed or reused under the stream has no scan */
        if (dir->pending && dir->scanlock
            && (dir->scanlock == dir->ownlock || dir->scanlock == lock))
            ExAllEnd(dir->scanlock, dir->buf, __DIR_EXALL_BUFSIZE,
                __DIR_EXALL_DATA, dir->eac);
        FreeDosObject(DOS_EXALLCONTROL, dir->eac);
        dir->eac = NULL;
    }
    dir->pending = FALSE;
}

/* Starts an ExAll() scan from the first entry; FALSE without memory.
   The scan runs on a lock of the stream's own: a handler may keep the
   state of a scan in the lock, AFS+ its one directory cursor, emul-handler
   its host directory stream, and Examine() or ExNext() on that lock, by
   fstat() on dirfd() for example, or a second stream on a dup() of the
   descriptor would move it. Without a lock of its own the stream scans on
   the descriptor's. */
static BOOL dir_start_scan(DIR *dir, BPTR lock)
{
    if (!dir->buf)
        dir->buf = malloc(__DIR_EXALL_BUFSIZE);
    if (dir->buf)
        dir->eac = AllocDosObject(DOS_EXALLCONTROL, NULL);
    if (!dir->eac)
        return FALSE;
    if (!dir->ownlock)
        dir->ownlock = DupLock(lock);
    dir->scanlock = dir->ownlock ? dir->ownlock : lock;
    dir->batched = FALSE;
    dir->next = NULL;
    dir->source = __DIR_EXALL;
    return TRUE;
}

/* A new scan from the first entry passes over the entries returned, by
   name: entries created or deleted since, or an order changed by the
   handler, neither repeat nor lose one */
static void dir_resume_mode(DIR *dir)
{
    dir_resume_none(dir);
    dir->skip = dir->taken;
    if (!dir->taken)
        return;
    if (!dir->seenlost
        && (dir->sorted = malloc(dir->taken * sizeof(UQUAD))))
    {
        memcpy(dir->sorted, dir->seen, dir->taken * sizeof(UQUAD));
        qsort(dir->sorted, dir->taken, sizeof(UQUAD), dir_hash_order);
        dir->nsorted = dir->taken;
        dir->resume = __DIR_RESUME_SEEN;
    }
    else
        dir->resume = __DIR_RESUME_COUNT;
}

/* Continues with ExNext() after the entries already returned, on the
   stream's own lock when it has one: 1, or -1 with errno set */
static int dir_to_exnext(DIR *dir, BPTR lock)
{
    dir_end_scan(dir, lock);
    dir->noexall = TRUE;
    dir->batched = FALSE;
    dir->next = NULL;
    dir->source = __DIR_START;
    if (!Examine(dir->ownlock ? dir->ownlock : lock, dir->priv))
    {
        errno = __stdc_ioerr2errno(IoErr());
        return -1;
    }
    dir_resume_mode(dir);
    dir->source = __DIR_EXNEXT;
    return 1;
}

/* The handler has no more entries */
static void dir_at_end(DIR *dir, BPTR lock)
{
    dir_end_scan(dir, lock);
    dir_resume_none(dir);
    dir->source = __DIR_END;
}

static void dir_restart(DIR *dir, BPTR lock)
{
    dir_end_scan(dir, lock);
    dir->source = __DIR_START;
    dir->batched = FALSE;
    dir->next = NULL;
    dir->taken = 0;
    dir->seenlost = FALSE;
    dir_resume_none(dir);
    dir->pos = 0;
    dir->doupath = __cwd_runtime_base()->doupath;
}

/* Reads the next batch into buf: 1 when it holds entries, 0 at the end of
   the directory, -1 when ExAll() cannot serve this directory */
static int dir_batch(DIR *dir)
{
    int empty = 0;
    ULONG entries;
    LONG error;
    BOOL more;

    dir->batched = FALSE;
    dir->next = NULL;
    do
    {
        more = ExAll(dir->scanlock, dir->buf, __DIR_EXALL_BUFSIZE,
            __DIR_EXALL_DATA, dir->eac);
        error = more ? 0 : IoErr();
        dir->pending = more;
        entries = dir->eac->eac_Entries;
    }
    while (more && !entries && ++empty < DIR_EMPTY_BATCHES);

    D(bug("[posixc] ExAll(%p) more=%d entries=%u error=%d\n",
        BADDR(dir->scanlock), more, entries, error));

    /* The entries of a failed call are not trusted: the stream reads them
       again another way, and reports a persistent error from there */
    if (more ? !entries : error != ERROR_NO_MORE_ENTRIES)
        return -1;
    if (!more)
    {
        /* The handler has ended the scan; nothing to tell it any more */
        FreeDosObject(DOS_EXALLCONTROL, dir->eac);
        dir->eac = NULL;
    }
    if (!entries)
        return 0;
    dir->next = dir->buf;
    /* seekdir() counts positions in a batch nothing is passed over in */
    dir->batched = dir->resume == __DIR_RESUME_NONE;
    dir->base = dir->taken;
    return 1;
}

/* The descriptor's lock, looked up once per call and only for a packet:
   an entry of buf needs none. FALSE with errno set when the descriptor is
   gone, holds another directory now, or no longer holds the lock of the
   stream's ExAll() scan. */
static BOOL dir_need_lock(DIR *dir, BPTR *lock)
{
    if (!*lock)
        *lock = dir_lock(dir);
    if (!*lock || ((struct FileLock *)BADDR(*lock))->fl_Key != dir->key
        || (dir->eac && dir->scanlock != dir->ownlock
        && dir->scanlock != *lock))
    {
        errno = EBADF;
        return FALSE;
    }
    return TRUE;
}

/* Next entry of the handler: 1 with name and type, 0 at the end, -1 with
   errno set */
static int dir_next(DIR *dir, const char **name, LONG *type)
{
    struct FileInfoBlock *fib = dir->priv;
    struct ExAllData *ed;
    BPTR lock = BNULL;
    LONG error;
    UQUAD hash;
    int result;

    for (;;)
    {
        if (dir->source != __DIR_END
            && !(dir->source == __DIR_EXALL && dir->next)
            && !dir_need_lock(dir, &lock))
            return -1;

        switch (dir->source)
        {
        case __DIR_START:
            if (!dir->noexall && dir_start_scan(dir, lock))
                continue;
            result = dir_to_exnext(dir, lock);
            if (result <= 0)
                return result;
            continue;

        case __DIR_EXALL:
            ed = dir->next;
            if (ed)
            {
                dir->next = ed->ed_Next;
                *name = (const char *)ed->ed_Name;
                *type = ed->ed_Type;
                break;
            }
            result = dir->eac ? dir_batch(dir) : 0;
            if (result < 0)
                result = dir_to_exnext(dir, lock);
            else if (result == 0)
                dir_at_end(dir, lock);
            if (result <= 0)
                return result;
            continue;

        case __DIR_EXNEXT:
            if (!ExNext(dir->ownlock ? dir->ownlock : lock, fib))
            {
                error = IoErr();
                if (error != ERROR_NO_MORE_ENTRIES)
                {
                    errno = __stdc_ioerr2errno(error);
                    return -1;
                }
                dir_at_end(dir, lock);
                return 0;
            }
            *name = (const char *)fib->fib_FileName;
            *type = fib->fib_DirEntryType;
            break;

        default:
            return 0;
        }

        if (dir_skipped(*name, dir->doupath))
            continue;
        hash = dir_hash(*name);
        if (dir->resume == __DIR_RESUME_SEEN)
        {
            if (bsearch(&hash, dir->sorted, dir->nsorted, sizeof(UQUAD),
                dir_hash_order))
            {
                if (--dir->skip == 0)
                    dir_resume_none(dir);
                continue;
            }
        }
        else if (dir->resume == __DIR_RESUME_COUNT)
        {
            if (--dir->skip == 0)
                dir_resume_none(dir);
            continue;
        }
        dir_seen_put(dir, dir->taken++, hash);
        return 1;
    }
}

/* No descriptor lookup and no packet for an entry in buf: a descriptor
   closed under the stream shows once the stream needs the handler again */
int __posixc_dir_read(DIR *dir, const char **name, unsigned char *type,
    unsigned long long *ino)
{
    LONG sttype;

    if (!dir)
    {
        errno = EFAULT;
        return 0;
    }

    if (dir->doupath && dir->pos < 2)
    {
        BPTR lock = BNULL;

        if (!dir_need_lock(dir, &lock))
            return 0;
        *name = dir->pos ? ".." : ".";
        *type = DT_DIR;
    }
    else
    {
        if (dir_next(dir, name, &sttype) <= 0)
            return 0;
        *type = dir_type(sttype);
    }
    *ino = dir_ino(dir, *name);
    if (dir->utf8 && !__names_ascii(*name))
    {
        __names_from_dos(*name, dir->name, sizeof(dir->name));
        *name = dir->name;
    }
    dir->pos++;
    return 1;
}

void __posixc_dir_rewind(DIR *dir)
{
    BPTR lock;

    if (!dir)
        return;
    lock = dir_lock(dir);
    if (lock)
        dir_restart(dir, lock);
}

void __posixc_dir_seek(DIR *dir, off_t offset)
{
    BOOL doupath;
    off_t first;
    struct ExAllData *ed;
    const char *name;
    ULONG want, n;
    LONG type;
    BPTR lock;
    int saved_errno = errno;

    if (!dir)
        return;
    lock = dir_lock(dir);
    if (!lock || offset == dir->pos)
        return;
    if (offset < 0)
        offset = 0;
    doupath = dir->doupath;
    first = doupath ? 2 : 0;   /* position of the first handler entry */
    want = offset > first ? offset - first : 0;

    /* Inside the batch that buf holds: no packet */
    if (dir->batched && offset >= first && want >= dir->base)
    {
        for (n = dir->base, ed = dir->buf; n < want && ed; ed = ed->ed_Next)
            if (!dir_skipped((const char *)ed->ed_Name, doupath))
                n++;
        if (n == want)
        {
            /* The entries before want count as passed */
            for (n = dir->base, ed = dir->buf; n < want; ed = ed->ed_Next)
                if (!dir_skipped((const char *)ed->ed_Name, doupath))
                    dir_seen_put(dir, n++, dir_hash((const char *)ed->ed_Name));
            dir->source = __DIR_EXALL;
            dir->next = ed;
            dir->taken = want;
            dir->pos = offset;
            return;
        }
    }

    /* Elsewhere: read on from here, or again from the first entry. Past
       the dots, pos is first + taken. */
    if (offset < dir->pos)
    {
        dir_restart(dir, lock);
        doupath = dir->doupath;
        first = doupath ? 2 : 0;
        want = offset > first ? offset - first : 0;
    }
    if (offset <= first)
    {
        dir->pos = offset;
        return;
    }
    while (dir->taken < want && dir_next(dir, &name, &type) > 0)
        ;
    dir->pos = first + dir->taken;
    errno = saved_errno;
}

void __posixc_dir_release(DIR *dir)
{
    dir_end_scan(dir, dir_lock(dir));
    if (dir->ownlock)
        UnLock(dir->ownlock);
    dir->ownlock = BNULL;
    free(dir->buf);
    dir->buf = NULL;
    dir->next = NULL;
    dir_resume_none(dir);
    free(dir->seen);
    dir->seen = NULL;
    dir->seenmax = 0;
}
