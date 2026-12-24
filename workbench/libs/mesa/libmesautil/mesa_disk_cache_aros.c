/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: Mesa's shader cache (util/disk_cache.h) for AROS.

    Compiled programs are kept in memory for the life of the screen and in
    one file per driver build, HOME:.cache/mesa_shader_cache/<id>.bin, that
    grows at its end. The next window or program finds them there instead of
    compiling and linking the same shaders again.

    One screen's cache is used by code of several modules, each with a copy
    of this file and a C library base of its own: the cache itself lives in
    Exec memory, and only what is returned to the caller comes from the
    caller's malloc(). The programs that share a file take turns with a
    public semaphore. A record that is not whole (the machine stopped while
    it was written) ends the file: what follows it is cut off.
*/

#ifdef ENABLE_SHADER_CACHE

#define __DOS_NOLIBBASE__

#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dosextens.h>
#include <dos/stdio.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/disk_cache.h"
#include "mesa_disk_cache_aros.h"

#define XXH_INLINE_ALL
#include "util/xxhash.h"

#define CACHE_FILE_MAGIC  0x3143534d            /* "MSC1" */
#define CACHE_REC_MAGIC   0x4352534d            /* "MSRC" */
#define CACHE_BUCKETS     1024
#define CACHE_MAX_BYTES   (64UL << 20)          /* a larger file is begun anew */
#define CACHE_MAX_ITEM    (16UL << 20)
#define CACHE_VERSION     1

#define REC_ITEM 0
#define REC_KEY  1                              /* disk_cache_put_key() */

struct cache_file_header
{
    ULONG magic, version;
    UBYTE id[BLAKE3_KEY_LEN];                   /* of the driver's keys */
};

struct cache_record
{
    ULONG magic, type, size, sum;               /* sum: type, key and data */
    UBYTE key[CACHE_KEY_SIZE];
};

struct cache_entry
{
    struct cache_entry *next;
    struct cache_record rec;
    UBYTE data[];
};

struct disk_cache
{
    struct SignalSemaphore lock;
    struct SignalSemaphore *filelock;
    APTR pool;
    UBYTE id[BLAKE3_KEY_LEN];
    ULONG bytes;                                /* in memory */
    BOOL onfile;
    char path[108];
    struct cache_entry *buckets[CACHE_BUCKETS];
};

static const char filelock_name[] = "Mesa shader cache";

static ULONG record_sum(const struct cache_record *rec, const void *data)
{
    return XXH32(data, rec->size, XXH32(rec->key, sizeof(rec->key), rec->type));
}

/* dos.library for the calling task; NULL when it is not a process. */
static struct DosLibrary *open_dos(void)
{
    if (FindTask(NULL)->tc_Node.ln_Type != NT_PROCESS)
        return NULL;
    return (struct DosLibrary *)OpenLibrary("dos.library", 39);
}

/* Where requesters of this process go; -1: nowhere, the call fails instead. */
static APTR set_window(APTR window)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    APTR old = me->pr_WindowPtr;

    me->pr_WindowPtr = window;
    return old;
}

/* The semaphore all programs share; made by the first and never freed. */
static struct SignalSemaphore *find_filelock(void)
{
    struct SignalSemaphore *sem, *mine;

    mine = AllocMem(sizeof(*mine), MEMF_PUBLIC | MEMF_CLEAR);
    if (mine)
        InitSemaphore(mine);
    Forbid();
    sem = FindSemaphore((STRPTR)filelock_name);
    if (!sem && mine)
    {
        mine->ss_Link.ln_Name = (char *)filelock_name;
        /* the name must outlive this module */
        char *name = AllocVec(sizeof(filelock_name), MEMF_PUBLIC);
        if (name)
        {
            memcpy(name, filelock_name, sizeof(filelock_name));
            mine->ss_Link.ln_Name = name;
            AddSemaphore(mine);
            sem = mine;
            mine = NULL;
        }
    }
    Permit();
    if (mine)
        FreeMem(mine, sizeof(*mine));
    return sem;
}

static struct cache_entry **find_entry(struct disk_cache *cache, const UBYTE *key, ULONG type)
{
    struct cache_entry **at = &cache->buckets[(key[0] | (key[1] << 8)) % CACHE_BUCKETS];

    while (*at && ((*at)->rec.type != type || memcmp((*at)->rec.key, key, CACHE_KEY_SIZE)))
        at = &(*at)->next;
    return at;
}

/* Memory for one entry; the caller fills in the data and links it. */
static struct cache_entry *new_entry(struct disk_cache *cache, const struct cache_record *rec)
{
    ULONG size = sizeof(struct cache_entry) + rec->size;
    struct cache_entry *e;

    if (cache->bytes + size > CACHE_MAX_BYTES)
        return NULL;
    e = AllocPooled(cache->pool, size);
    if (e)
    {
        e->next = NULL;
        e->rec = *rec;
        cache->bytes += size;
    }
    return e;
}

static void drop_entry(struct disk_cache *cache, struct cache_entry *e)
{
    ULONG size = sizeof(struct cache_entry) + e->rec.size;

    cache->bytes -= size;
    FreePooled(cache->pool, e, size);
}

static void link_entry(struct disk_cache *cache, struct cache_entry *e)
{
    struct cache_entry **at = find_entry(cache, e->rec.key, e->rec.type), *old = *at;

    if (old)
    {
        e->next = old->next;
        drop_entry(cache, old);
    }
    *at = e;
}

/* The caches of other driver builds are of no use any more: they go when a
 * new file is begun. */
static void delete_others(struct DosLibrary *DOSBase, CONST_STRPTR dir)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    BPTR lock = Lock(dir, SHARED_LOCK), old;
    char victim[8][32];
    int n = 0;

    if (fib && lock && Examine(lock, fib))
        while (n < 8 && ExNext(lock, fib))
        {
            size_t len = strlen((char *)fib->fib_FileName);

            if (fib->fib_DirEntryType < 0 && len > 4 && len < sizeof(victim[0]) &&
                !strcmp((char *)fib->fib_FileName + len - 4, ".bin"))
                strcpy(victim[n++], (char *)fib->fib_FileName);
        }
    if (lock)
    {
        old = CurrentDir(lock);
        while (n > 0)
            DeleteFile((STRPTR)victim[--n]);
        CurrentDir(old);
        UnLock(lock);
    }
    if (fib)
        FreeDosObject(DOS_FIB, fib);
}

static BOOL write_header(struct disk_cache *cache, struct DosLibrary *DOSBase, BPTR fh)
{
    struct cache_file_header head = { CACHE_FILE_MAGIC, CACHE_VERSION };

    memcpy(head.id, cache->id, sizeof(head.id));
    return Write(fh, &head, sizeof(head)) == sizeof(head);
}

/* Read the file, or begin it. Called with the file semaphore held. */
static BOOL load_file(struct disk_cache *cache, struct DosLibrary *DOSBase, CONST_STRPTR dir)
{
    struct cache_file_header head;
    struct cache_record rec;
    ULONG good = sizeof(head);
    LONG n = 0;
    BPTR fh = Open(cache->path, MODE_OLDFILE);
    BOOL ok;

    if (fh && (Read(fh, &head, sizeof(head)) != sizeof(head) ||
               head.magic != CACHE_FILE_MAGIC || head.version != CACHE_VERSION ||
               memcmp(head.id, cache->id, sizeof(head.id))))
    {
        Close(fh);
        fh = BNULL;
    }
    if (!fh)
    {
begin:
        delete_others(DOSBase, dir);
        if (!(fh = Open(cache->path, MODE_NEWFILE)))
            return FALSE;
        ok = write_header(cache, DOSBase, fh);
        return Close(fh) && ok;
    }

    SetVBuf(fh, NULL, BUF_FULL, 262144);
    while ((n = FRead(fh, &rec, sizeof(rec), 1)) == 1)
    {
        struct cache_entry *e;

        if (rec.magic != CACHE_REC_MAGIC || rec.type > REC_KEY || rec.size > CACHE_MAX_ITEM)
            break;
        if (!(e = new_entry(cache, &rec)))
        {
            /* full: begin anew, what this program still uses stays in memory */
            Close(fh);
            goto begin;
        }
        if ((rec.size && FRead(fh, e->data, rec.size, 1) != 1) || record_sum(&rec, e->data) != rec.sum)
        {
            drop_entry(cache, e);
            break;
        }
        link_entry(cache, e);
        good += sizeof(rec) + rec.size;
    }
    Close(fh);

    /* A record that is not whole: go on after the last good one. */
    if ((fh = Open(cache->path, MODE_OLDFILE)))
    {
        LONG end;

        Seek(fh, 0, OFFSET_END);
        end = Seek(fh, 0, OFFSET_BEGINNING);
        ok = end == (LONG)good || SetFileSize(fh, good, OFFSET_BEGINNING) == (LONG)good;
        Close(fh);
        return ok;
    }
    return FALSE;
}

static void append_record(struct disk_cache *cache, const struct cache_entry *e)
{
    struct DosLibrary *DOSBase;
    LONG size = sizeof(e->rec) + e->rec.size, at;
    BOOL ok = FALSE;
    BPTR fh;

    if (!cache->onfile || !(DOSBase = open_dos()))
        return;
    ObtainSemaphore(cache->filelock);
    if ((fh = Open(cache->path, MODE_OLDFILE)))
    {
        Seek(fh, 0, OFFSET_END);
        at = Seek(fh, 0, OFFSET_CURRENT);
        /* record and data lie one after the other in the entry */
        ok = at >= (LONG)sizeof(struct cache_file_header) && Write(fh, &e->rec, size) == size;
        if (!ok && at > 0)
            SetFileSize(fh, at, OFFSET_BEGINNING);
        if (!Close(fh))
            ok = FALSE;
    }
    ReleaseSemaphore(cache->filelock);
    if (!ok)
        cache->onfile = FALSE;
    CloseLibrary((struct Library *)DOSBase);
}

bool disk_cache_aros_hash_file(const char *name, blake3_hasher *ctx)
{
    const ULONG size = 1 << 20;
    struct DosLibrary *DOSBase = open_dos();
    APTR window = NULL;
    BOOL ok = FALSE;
    LONG n = -1;
    UBYTE *buf;
    BPTR fh;

    if (!DOSBase)
        return false;
    window = set_window((APTR)-1);
    if ((buf = AllocVec(size, MEMF_ANY)) && (fh = Open((STRPTR)name, MODE_OLDFILE)))
    {
        while ((n = Read(fh, buf, size)) > 0)
        {
            _mesa_blake3_update(ctx, buf, n);
            ok = TRUE;
        }
        Close(fh);
    }
    FreeVec(buf);
    set_window(window);
    CloseLibrary((struct Library *)DOSBase);
    return ok && n == 0;
}

struct disk_cache *disk_cache_create(const char *gpu_name, const char *driver_id, uint64_t driver_flags)
{
    static const char *const dirs[] = { "HOME:.cache", "HOME:.cache/mesa_shader_cache" };
    struct DosLibrary *DOSBase;
    struct disk_cache *cache;
    UBYTE sizes[2] = { CACHE_VERSION, sizeof(void *) };
    blake3_hasher ctx;

    cache = AllocVec(sizeof(*cache), MEMF_PUBLIC | MEMF_CLEAR);
    if (!cache)
        return NULL;
    InitSemaphore(&cache->lock);
    cache->pool = CreatePool(MEMF_PUBLIC, 262144, 131072);
    if (!cache->pool)
    {
        FreeVec(cache);
        return NULL;
    }

    _mesa_blake3_init(&ctx);
    _mesa_blake3_update(&ctx, sizes, sizeof(sizes));
    _mesa_blake3_update(&ctx, gpu_name, strlen(gpu_name) + 1);
    _mesa_blake3_update(&ctx, driver_id, strlen(driver_id) + 1);
    _mesa_blake3_update(&ctx, &driver_flags, sizeof(driver_flags));
    _mesa_blake3_final(&ctx, cache->id);

    if ((cache->filelock = find_filelock()) && (DOSBase = open_dos()))
    {
        /* no requester where there is no HOME: - then the cache is in memory only */
        APTR window = set_window((APTR)-1);
        LONG err = IoErr();
        unsigned i;
        BPTR lock = BNULL;

        ObtainSemaphore(cache->filelock);
        for (i = 0; i < 2; i++)
        {
            if (lock)
                UnLock(lock);
            if (!(lock = Lock(dirs[i], SHARED_LOCK)) && (lock = CreateDir(dirs[i])))
                ChangeMode(CHANGE_LOCK, lock, SHARED_LOCK);
            if (!lock)
                break;
        }
        if (lock)
        {
            UnLock(lock);
            snprintf(cache->path, sizeof(cache->path), "%s/%02x%02x%02x%02x%02x%02x%02x%02x.bin", dirs[1],
                     cache->id[0], cache->id[1], cache->id[2], cache->id[3],
                     cache->id[4], cache->id[5], cache->id[6], cache->id[7]);
            cache->onfile = load_file(cache, DOSBase, dirs[1]);
        }
        ReleaseSemaphore(cache->filelock);
        SetIoErr(err);
        set_window(window);
        CloseLibrary((struct Library *)DOSBase);
    }
    return cache;
}

struct disk_cache *disk_cache_create_custom(const char *gpu_name, const char *driver_id,
    uint64_t driver_flags, const char *cache_dir_name, uint32_t max_size)
{
    return NULL;
}

void disk_cache_destroy(struct disk_cache *cache)
{
    if (!cache)
        return;
    DeletePool(cache->pool);
    FreeVec(cache);
}

void disk_cache_wait_for_idle(struct disk_cache *cache)
{
}

static void put_record(struct disk_cache *cache, const cache_key key, ULONG type, const void *data, size_t size)
{
    struct cache_record rec = { CACHE_REC_MAGIC, type, size };
    struct cache_entry *e;

    if (size > CACHE_MAX_ITEM)
        return;
    memcpy(rec.key, key, sizeof(rec.key));
    rec.sum = record_sum(&rec, data);

    ObtainSemaphore(&cache->lock);
    e = *find_entry(cache, key, type);
    if (!(e && e->rec.size == rec.size && e->rec.sum == rec.sum) && (e = new_entry(cache, &rec)))
    {
        memcpy(e->data, data, size);
        link_entry(cache, e);
        append_record(cache, e);
    }
    ReleaseSemaphore(&cache->lock);
}

void disk_cache_put(struct disk_cache *cache, const cache_key key, const void *data, size_t size,
    struct cache_item_metadata *cache_item_metadata)
{
    put_record(cache, key, REC_ITEM, data, size);
}

void disk_cache_put_nocopy(struct disk_cache *cache, const cache_key key, void *data, size_t size,
    struct cache_item_metadata *cache_item_metadata)
{
    put_record(cache, key, REC_ITEM, data, size);
    free(data);
}

void disk_cache_remove(struct disk_cache *cache, const cache_key key)
{
    struct cache_entry **at, *e;

    /* only from memory: a later record of the same key replaces the one in the file */
    ObtainSemaphore(&cache->lock);
    at = find_entry(cache, key, REC_ITEM);
    if ((e = *at))
    {
        *at = e->next;
        drop_entry(cache, e);
    }
    ReleaseSemaphore(&cache->lock);
}

void *disk_cache_get(struct disk_cache *cache, const cache_key key, size_t *size)
{
    struct cache_entry *e;
    void *data = NULL;

    if (size)
        *size = 0;
    ObtainSemaphoreShared(&cache->lock);
    if ((e = *find_entry(cache, key, REC_ITEM)) && (data = malloc(e->rec.size ? e->rec.size : 1)))
    {
        memcpy(data, e->data, e->rec.size);
        if (size)
            *size = e->rec.size;
    }
    ReleaseSemaphore(&cache->lock);
    return data;
}

void disk_cache_put_key(struct disk_cache *cache, const cache_key key)
{
    put_record(cache, key, REC_KEY, "", 0);
}

bool disk_cache_has_key(struct disk_cache *cache, const cache_key key)
{
    bool found;

    ObtainSemaphoreShared(&cache->lock);
    found = *find_entry(cache, key, REC_KEY) != NULL;
    ReleaseSemaphore(&cache->lock);
    return found;
}

void disk_cache_compute_key(struct disk_cache *cache, const void *data, size_t size, cache_key key)
{
    blake3_hasher ctx;

    _mesa_blake3_init(&ctx);
    _mesa_blake3_update(&ctx, cache->id, sizeof(cache->id));
    _mesa_blake3_update(&ctx, data, size);
    _mesa_blake3_final(&ctx, key);
}

void disk_cache_set_callbacks(struct disk_cache *cache, disk_cache_put_cb put, disk_cache_get_cb get)
{
}

#endif /* ENABLE_SHADER_CACHE */
