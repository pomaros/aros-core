/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    HOST check of the directory stream code: the production __dirdesc.c
    runs against modeled handlers. usage: test SCENARIO
*/

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "__dirdesc.h"

int __posixc_dir_read(DIR *, const char **, unsigned char *,
    unsigned long long *);

/* ---- the modeled directory ------------------------------------------- */

#define MAXE 1200

enum kind
{
    NATIVE,     /* ExAll() with its state in the control, like ram-handler */
    CURSOR,     /* one cursor per lock, like AFS+: Examine()/ExNext() on the
                   lock refuse the continuation with ERROR_OBJECT_IN_USE */
    REFUSED,    /* ExAll() fails with ERROR_BAD_NUMBER */
    FAILMID,    /* every third ExAll() call fails */
    EMPTIES,    /* every second ExAll() call promises more and gives none */
    CURSORFAIL  /* CURSOR whose third ExAll() call fails */
};

#define IS_CURSOR(k) ((k) == CURSOR || (k) == CURSORFAIL)

static struct
{
    enum kind kind;
    int cap;                    /* entries per ExAll() reply */
    int n;
    char name[MAXE][300];
    LONG type[MAXE];
    int gone[MAXE];
    int reversed;               /* the handler lists from the last entry */
    int nodup;                  /* DupLock() fails */
} dirm;

/* Entry at listing position p */
static int at(int p)
{
    return dirm.reversed ? dirm.n - 1 - p : p;
}

struct lockm
{
    struct FileLock fl;         /* first: BADDR(lock) is a FileLock */
    int live;
    IPTR cursor_owner;          /* CURSOR: the control that owns the cursor */
    int exnext_pos;             /* CURSOR: ExNext() position of the lock */
};

static struct lockm locks[8];
static LONG ioerr;
static int calls_exall, calls_exnext, calls_examine, calls_exallend;
static int eac_live, fib_live, dup_live, calls_dup;
static struct PosixCIntBase base;
static fcb the_fcb;
static fdesc the_desc = { &the_fcb };

struct PosixCIntBase *__cwd_runtime_base(void) { return &base; }
int __stdc_ioerr2errno(int e) { return 1000 + e; }
static int calls_getfdesc;
fdesc *__getfdesc(int fd)
{
    calls_getfdesc++;
    return fd == 3 ? &the_desc : NULL;
}
LONG IoErr(void) { return ioerr; }

static struct lockm *lockm(BPTR lock)
{
    struct lockm *l = (struct lockm *)lock;

    assert(l >= locks && l < locks + 8 && l->live);
    return l;
}

static BPTR new_lock(void)
{
    int i;

    for (i = 0; i < 8; i++)
        if (!locks[i].live)
        {
            memset(&locks[i], 0, sizeof(locks[i]));
            locks[i].live = 1;
            locks[i].fl.fl_Key = 0x1234;
            return (BPTR)&locks[i];
        }
    abort();
}

BPTR DupLock(BPTR lock)
{
    lockm(lock);
    calls_dup++;
    if (dirm.nodup)
    {
        ioerr = ERROR_NO_FREE_STORE;
        return BNULL;
    }
    dup_live++;
    return new_lock();
}

void UnLock(BPTR lock)
{
    lockm(lock)->live = 0;
    dup_live--;
}

APTR AllocDosObject(ULONG type, void *tags)
{
    (void)tags;
    assert(type == DOS_EXALLCONTROL || type == DOS_FIB);
    if (type == DOS_EXALLCONTROL)
        eac_live++;
    else
        fib_live++;
    return calloc(1, type == DOS_FIB ? sizeof(struct FileInfoBlock)
        : sizeof(struct ExAllControl));
}

void FreeDosObject(ULONG type, APTR object)
{
    if (type == DOS_EXALLCONTROL)
        eac_live--;
    else
        fib_live--;
    free(object);
}

/* Listing position of the next live entry at or after position p */
static int live_from(int p)
{
    while (p < dirm.n && dirm.gone[at(p)])
        p++;
    return p;
}

BOOL Examine(BPTR lock, struct FileInfoBlock *fib)
{
    lockm(lock)->cursor_owner = 0;
    lockm(lock)->exnext_pos = 0;
    calls_examine++;
    fib->fib_DiskKey = 0;
    fib->fib_DirEntryType = ST_USERDIR;
    strcpy(fib->fib_FileName, "dir");
    return TRUE;
}

BOOL ExNext(BPTR lock, struct FileInfoBlock *fib)
{
    int i;

    struct lockm *l = lockm(lock);

    l->cursor_owner = 0;
    calls_exnext++;
    /* AFS+ walks with the lock's cursor, not with the FileInfoBlock */
    i = live_from(IS_CURSOR(dirm.kind) ? l->exnext_pos : (int)fib->fib_DiskKey);
    if (i >= dirm.n)
    {
        ioerr = ERROR_NO_MORE_ENTRIES;
        return FALSE;
    }
    snprintf(fib->fib_FileName, sizeof(fib->fib_FileName), "%s",
        dirm.name[at(i)]);
    fib->fib_DirEntryType = dirm.type[at(i)];
    fib->fib_DiskKey = i + 1;
    l->exnext_pos = i + 1;
    return TRUE;
}

/* eac_LastKey: the next index + 1 */
BOOL ExAll(BPTR lock, struct ExAllData *buffer, LONG size, LONG data,
    struct ExAllControl *control)
{
    struct lockm *l = lockm(lock);
    char *cur = (char *)buffer, *end = cur + size;
    struct ExAllData *last = NULL, *e;
    int i, served = 0;

    calls_exall++;
    assert(data == ED_DATE);
    assert(((IPTR)buffer & 7) == 0);
    control->eac_Entries = 0;
    if (dirm.kind == REFUSED)
    {
        ioerr = ERROR_BAD_NUMBER;
        return FALSE;
    }
    if (control->eac_LastKey == 0)
    {
        control->eac_LastKey = 1;
        l->cursor_owner = (IPTR)control;
    }
    else if (IS_CURSOR(dirm.kind) && l->cursor_owner != (IPTR)control)
    {
        ioerr = ERROR_OBJECT_IN_USE;
        return FALSE;
    }
    if ((dirm.kind == FAILMID || dirm.kind == CURSORFAIL)
        && calls_exall % 3 == 0)
    {
        ioerr = ERROR_SEEK_ERROR;
        return FALSE;
    }
    if (dirm.kind == EMPTIES && calls_exall % 2 == 0)
        return TRUE;
    for (i = live_from(control->eac_LastKey - 1); i < dirm.n;
        i = live_from(i + 1))
    {
        size_t need = offsetof(struct ExAllData, ed_Comment)
            + strlen(dirm.name[at(i)]) + 1;

        need = (need + 7) & ~(size_t)7;
        if (served == dirm.cap || cur + need > end)
            break;
        e = (struct ExAllData *)cur;
        e->ed_Next = NULL;
        e->ed_Name = (UBYTE *)cur + offsetof(struct ExAllData, ed_Comment);
        strcpy((char *)e->ed_Name, dirm.name[at(i)]);
        e->ed_Type = dirm.type[at(i)];
        if (last)
            last->ed_Next = e;
        last = e;
        cur += need;
        served++;
        control->eac_LastKey = i + 2;
    }
    control->eac_Entries = served;
    if (i >= dirm.n)
    {
        l->cursor_owner = 0;
        ioerr = ERROR_NO_MORE_ENTRIES;
        return FALSE;
    }
    return TRUE;
}

void ExAllEnd(BPTR lock, struct ExAllData *buffer, LONG size, LONG data,
    struct ExAllControl *control)
{
    (void)buffer; (void)size; (void)data;
    lockm(lock)->cursor_owner = 0;
    control->eac_LastKey = 0;
    calls_exallend++;
}

/* ---- streams -------------------------------------------------------- */

static DIR *open_stream(void)
{
    DIR *d = calloc(1, sizeof(DIR));

    d->fd = 3;
    d->priv = AllocDosObject(DOS_FIB, NULL);
    __posixc_dir_init(d);
    Examine(the_fcb.handle, d->priv);
    return d;
}

static void close_stream(DIR *d)
{
    __posixc_dir_release(d);
    FreeDosObject(DOS_FIB, d->priv);
    free(d);
}

static const char *next(DIR *d)
{
    const char *name;
    unsigned char type;
    unsigned long long ino;

    if (!__posixc_dir_read(d, &name, &type, &ino))
        return NULL;
    assert(ino != 0);
    return name;
}

static void setup(enum kind kind, int n, int cap)
{
    int i;

    memset(&dirm, 0, sizeof(dirm));
    memset(locks, 0, sizeof(locks));
    dirm.kind = kind;
    dirm.cap = cap;
    dirm.n = n;
    for (i = 0; i < n; i++)
    {
        snprintf(dirm.name[i], sizeof(dirm.name[i]), "e%04d%.*s", i, i % 90,
            "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
        dirm.type[i] = i % 7 ? ST_FILE : ST_USERDIR;
    }
    the_fcb.handle = new_lock();
    the_fcb.privflags = _FCB_ISDIR;
    dup_live = 0;
    calls_exall = calls_exnext = calls_examine = calls_exallend = 0;
    calls_dup = calls_getfdesc = 0;
}

/* Reads the whole stream; every live entry exactly once and in order */
static void expect_all(DIR *d, int from)
{
    const char *name;
    int i = live_from(from), saved = errno;

    if (base.doupath && d->pos == 0)
    {
        assert(!strcmp(next(d), "."));
        assert(!strcmp(next(d), ".."));
    }
    while ((name = next(d)))
    {
        assert(i < dirm.n);
        if (strcmp(name, dirm.name[i]))
        {
            fprintf(stderr, "got %s expected %s\n", name, dirm.name[i]);
            assert(0);
        }
        i = live_from(i + 1);
    }
    assert(i == dirm.n);
    assert(errno == saved);
    /* past the end: no more calls */
    i = calls_exall + calls_exnext;
    assert(!next(d) && !next(d));
    assert(i == calls_exall + calls_exnext);
}

static void check_released(void)
{
    assert(eac_live == 0);
    assert(fib_live == 0);
    assert(dup_live == 0);
}

static void listing(enum kind kind, int n, int cap, int doupath)
{
    DIR *d;

    base.doupath = doupath;
    setup(kind, n, cap);
    d = open_stream();
    expect_all(d, 0);
    if (kind == EMPTIES)
        assert(calls_exnext == 0);
    if (kind == NATIVE || kind == CURSOR)
    {
        /* one call per batch; the model says the end with the last one */
        int want = n ? (n + cap - 1) / cap : 1;

        /* a buffer-bound reply holds fewer */
        if (cap <= 32 ? calls_exall != want : calls_exall < want)
        {
            fprintf(stderr, "n=%d cap=%d: %d ExAll calls, expected %d\n", n,
                cap, calls_exall, want);
            assert(0);
        }
        assert(calls_exnext == 0);
        /* one descriptor lookup per packet, opendir(), the dots and the end */
        assert(calls_getfdesc <= calls_exall + 4);
    }
    close_stream(d);
    check_released();
}

static void scenario_listing(void)
{
    static const int sizes[] = { 0, 1, 2, 31, 32, 33, 63, 64, 65, 1000 };
    unsigned k;
    int doupath;

    for (doupath = 0; doupath < 2; doupath++)
        for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++)
        {
            listing(NATIVE, sizes[k], 32, doupath);
            listing(NATIVE, sizes[k], 1000, doupath);
            listing(CURSOR, sizes[k], 32, doupath);
            listing(REFUSED, sizes[k], 32, doupath);
            listing(FAILMID, sizes[k], 32, doupath);
            listing(EMPTIES, sizes[k], 32, doupath);
            listing(CURSORFAIL, sizes[k], 32, doupath);
        }
}

/* A rewind or a close in the middle ends the handler's scan */
static void scenario_restart(void)
{
    DIR *d;
    int i;

    base.doupath = 1;
    setup(NATIVE, 200, 32);
    d = open_stream();
    for (i = 0; i < 50; i++)
        assert(next(d));
    __posixc_dir_rewind(d);
    assert(calls_exallend == 1 && eac_live == 0 && d->pos == 0);
    expect_all(d, 0);
    __posixc_dir_rewind(d);
    for (i = 0; i < 40; i++)
        assert(next(d));
    close_stream(d);
    assert(calls_exallend == 2);
    check_released();

    /* the last batch: the handler has ended the scan itself */
    setup(NATIVE, 20, 32);
    d = open_stream();
    for (i = 0; i < 5; i++)
        assert(next(d));
    close_stream(d);
    assert(calls_exallend == 0);
    check_released();
}

static void scenario_seek(void)
{
    static long pos[300];
    static char name[300][300];
    static const int probe[] = { 0, 1, 2, 3, 33, 34, 35, 66, 67, 201, 202,
        150, 40, 2, 0 };
    const char *e;
    unsigned k;
    int n = 0, c;
    DIR *d;

    base.doupath = 1;
    setup(NATIVE, 200, 32);
    d = open_stream();
    for (;;)
    {
        pos[n] = d->pos;
        if (!(e = next(d)))
            break;
        strcpy(name[n++], e);
    }
    assert(n == 202);
    for (k = 0; k < sizeof(probe) / sizeof(probe[0]); k++)
    {
        __posixc_dir_seek(d, pos[probe[k]]);
        assert(d->pos == pos[probe[k]]);
        e = next(d);
        if (probe[k] == n)
            assert(!e);
        else
            assert(e && !strcmp(e, name[probe[k]]));
    }
    /* inside the batch in buf: no call */
    __posixc_dir_rewind(d);
    for (k = 0; k < 12; k++)
        next(d);
    c = calls_exall;
    __posixc_dir_seek(d, 5);
    assert(!strcmp(next(d), name[5]));
    __posixc_dir_seek(d, 20);
    assert(!strcmp(next(d), name[20]));
    __posixc_dir_seek(d, 2 + 32);   /* the end of the first batch */
    assert(calls_exall == c);
    assert(!strcmp(next(d), name[34]));
    assert(calls_exall == c + 1);
    /* forward: reads on, without starting the scan again */
    c = calls_exallend;
    __posixc_dir_seek(d, 150);
    assert(!strcmp(next(d), name[150]));
    __posixc_dir_seek(d, 202);
    assert(!next(d));
    assert(calls_exallend == c);
    /* backward from the end: from the first entry again */
    __posixc_dir_seek(d, 100);
    assert(!strcmp(next(d), name[100]));
    close_stream(d);
    check_released();
}

/* AFS+: fstat() of dirfd() examines the descriptor's lock in the middle;
   the stream scans on a lock of its own, by ExAll() or by ExNext() */
static void scenario_cursor(void)
{
    struct FileInfoBlock fib;
    const char *e;
    int i = 0, k, pass;
    DIR *d;

    base.doupath = 0;
    setup(CURSOR, 300, 32);
    d = open_stream();
    for (pass = 0; pass < 2; pass++)
    {
        k = calls_exall;
        for (i = 0; (e = next(d)); i++)
        {
            assert(!strcmp(e, dirm.name[i]));
            if (i % 45 == 0)
                Examine(the_fcb.handle, &fib);
        }
        assert(i == 300 && calls_exall - k == 300 / 32 + 1);
        assert(calls_exnext == 0 && calls_dup == 1 && dup_live == 1);
        __posixc_dir_rewind(d);
    }
    close_stream(d);
    check_released();

    /* ExAll() fails in the middle: ExNext() goes on on the same own lock */
    setup(CURSORFAIL, 300, 32);
    d = open_stream();
    for (i = 0; (e = next(d)); i++)
    {
        assert(!strcmp(e, dirm.name[i]));
        if (i % 45 == 0)
            Examine(the_fcb.handle, &fib);
    }
    assert(i == 300 && calls_exnext > 0 && calls_dup == 1);
    close_stream(d);
    check_released();

    /* no lock of its own: the descriptor's lock, ended on rewind */
    setup(CURSOR, 100, 32);
    dirm.nodup = 1;
    d = open_stream();
    for (i = 0; i < 40; i++)
        assert(!strcmp(next(d), dirm.name[i]));
    __posixc_dir_rewind(d);
    assert(calls_exallend == 1);
    expect_all(d, 0);
    close_stream(d);
    check_released();
}

/* Entries removed during the listing: none twice, the others once */
static void scenario_changes(void)
{
    const char *e;
    int seen[MAXE] = { 0 }, i, k, n = 0;
    enum kind kind;
    DIR *d;

    for (kind = NATIVE; kind <= CURSORFAIL; kind++)
    {
        base.doupath = 0;
        setup(kind, 500, 32);
        memset(seen, 0, sizeof(seen));
        d = open_stream();
        while ((e = next(d)))
        {
            k = atoi(e + 1);
            assert(++seen[k] == 1);
            if (++n == 40)
                for (i = 0; i < 500; i += 3)
                    dirm.gone[i] = 1;
        }
        for (i = 0; i < 500; i++)
            assert(seen[i] || dirm.gone[i]);
        close_stream(d);
        check_released();
        n = 0;
    }
}

/* The handler lists in another order when the stream scans again */
static void scenario_reorder(void)
{
    struct FileInfoBlock fib;
    const char *e;
    int seen[MAXE] = { 0 }, n = 0, k;
    DIR *d;

    base.doupath = 1;
    setup(CURSORFAIL, 400, 32);
    d = open_stream();
    while ((e = next(d)))
    {
        if (e[0] == '.')
            continue;
        k = atoi(e + 1);
        assert(++seen[k] == 1);
        if (++n == 50)
        {
            Examine(the_fcb.handle, &fib);
            dirm.reversed = 1;
        }
    }
    assert(calls_exnext > 0);
    assert(n == 400);
    close_stream(d);
    check_released();
}

static void scenario_badfd(void)
{
    const char *name;
    unsigned char type;
    unsigned long long ino;
    int i, c;
    DIR *d;

    base.doupath = 0;
    setup(NATIVE, 10, 32);
    d = open_stream();
    d->fd = 9;
    errno = 0;
    assert(!__posixc_dir_read(d, &name, &type, &ino) && errno == EBADF);
    d->fd = 3;
    close_stream(d);
    check_released();

    /* Closed in the middle of a batch: the batch's entries, then EBADF,
       and no packet on a lock that is not the stream's any more */
    setup(NATIVE, 100, 32);
    d = open_stream();
    for (i = 0; i < 10; i++)
        assert(next(d));
    d->fd = 9;
    c = calls_exall;
    for (; i < 32; i++)
        assert(__posixc_dir_read(d, &name, &type, &ino)
            && !strcmp(name, dirm.name[i]));
    errno = 0;
    assert(!__posixc_dir_read(d, &name, &type, &ino) && errno == EBADF);
    assert(calls_exall == c);
    /* the descriptor now holds another lock of the same directory: the
       stream goes on with its own */
    d->fd = 3;
    the_fcb.handle = new_lock();
    for (; i < 100; i++)
        assert(__posixc_dir_read(d, &name, &type, &ino)
            && !strcmp(name, dirm.name[i]));
    assert(!__posixc_dir_read(d, &name, &type, &ino));
    close_stream(d);
    assert(eac_live == 0 && fib_live == 0 && dup_live == 0);

    /* the same without a lock of its own: the scan's lock is gone */
    setup(NATIVE, 100, 32);
    dirm.nodup = 1;
    d = open_stream();
    for (i = 0; i < 10; i++)
        assert(next(d));
    the_fcb.handle = new_lock();
    c = calls_exall;
    for (; i < 32; i++)
        assert(next(d));
    errno = 0;
    assert(!__posixc_dir_read(d, &name, &type, &ino) && errno == EBADF);
    assert(calls_exall == c);
    close_stream(d);
    assert(calls_exallend == 0);
    assert(eac_live == 0 && fib_live == 0 && dup_live == 0);

    /* reused for another directory while the stream reads by ExNext() */
    setup(REFUSED, 100, 32);
    d = open_stream();
    for (i = 0; i < 10; i++)
        assert(next(d));
    c = calls_exnext;
    the_fcb.handle = new_lock();
    ((struct lockm *)the_fcb.handle)->fl.fl_Key = 0x5678;
    errno = 0;
    assert(!__posixc_dir_read(d, &name, &type, &ino) && errno == EBADF);
    assert(calls_exnext == c);
    close_stream(d);
    assert(eac_live == 0 && fib_live == 0 && dup_live == 0);
}

int main(int argc, char **argv)
{
    const char *s = argc > 1 ? argv[1] : "";

    if (!strcmp(s, "listing"))
        scenario_listing();
    else if (!strcmp(s, "restart"))
        scenario_restart();
    else if (!strcmp(s, "seek"))
        scenario_seek();
    else if (!strcmp(s, "cursor"))
        scenario_cursor();
    else if (!strcmp(s, "changes"))
        scenario_changes();
    else if (!strcmp(s, "reorder"))
        scenario_reorder();
    else if (!strcmp(s, "badfd"))
        scenario_badfd();
    else
        return 2;
    printf("%s PASS\n", s);
    return 0;
}
