/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    readdir() and its positions over a real filesystem handler.

    usage: readdir_batch [DIR [COUNT [ROUNDS [measure]]]]

    Works in a new directory below DIR (default RAM:, or /RAM with POSIX
    paths) and removes it at the end. COUNT (default 1000) is the size of
    the large directory, ROUNDS (default 20) the number of timed listings;
    "measure" runs the listing figures alone. The last line is
    "readdir_batch result=PASS" or "result=FAIL"; the verdict, the figures
    and the name of each test as it starts also go to the debug console.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/exall.h>
#include <exec/libraries.h>
#include <aros/libcall.h>

#include <stdarg.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef NIX_PATHS
#define DEFAULT_BASE "/RAM"
#define DOTS 2          /* "." and ".." start every stream */
#else
#define DEFAULT_BASE "RAM:"
#define DOTS 0
#endif

#define MAXN 4096

/* The name lists live on the stack */
ULONG __stack = 512 * 1024;

static int failures, passes;
static char top[1024];

static void check(int ok, const char *test, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void check(int ok, const char *test, const char *fmt, ...)
{
    va_list ap;

    if (ok)
        return;
    failures++;
    printf("FAIL %s: ", test);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

static void done(const char *test, int before)
{
    if (failures == before)
    {
        passes++;
        printf("ok   %s\n", test);
    }
}

static void path_of(char *out, size_t size, const char *dir, const char *name)
{
    size_t n = strlen(dir);

    if (n && dir[n - 1] != ':' && dir[n - 1] != '/')
        snprintf(out, size, "%s/%s", dir, name);
    else
        snprintf(out, size, "%s%s", dir, name);
}

static int make_file(const char *dir, const char *name)
{
    char path[1024];
    int fd;

    path_of(path, sizeof(path), dir, name);
    fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    close(fd);
    return 0;
}

static int remove_file(const char *dir, const char *name)
{
    char path[1024];

    path_of(path, sizeof(path), dir, name);
    return unlink(path);
}

static void make_dir(char *out, size_t size, const char *name)
{
    path_of(out, size, top, name);
    if (mkdir(out, 0755) != 0)
        printf("mkdir %s: %s\n", out, strerror(errno));
}

/* A sorted list of names */
struct names
{
    int n;
    char *name[MAXN];
};

static int cmp(const void *a, const void *b)
{
    return strcmp(*(char * const *)a, *(char * const *)b);
}

static void names_add(struct names *l, const char *name)
{
    if (l->n < MAXN)
        l->name[l->n++] = strdup(name);
}

static void names_sort(struct names *l)
{
    qsort(l->name, l->n, sizeof(char *), cmp);
}

static void names_free(struct names *l)
{
    while (l->n)
        free(l->name[--l->n]);
}

static int names_find(const struct names *l, const char *name)
{
    char *key = (char *)name;
    char **hit = bsearch(&key, l->name, l->n, sizeof(char *), cmp);

    return hit ? hit - l->name : -1;
}

/* Reads a stream to its end. Checks the leading dots, d_off, the end and
   errno; returns the names in the order read. */
static int drain(DIR *d, struct names *out, const char *test)
{
    struct dirent *e;
    long pos;
    int i = 0;

    for (;;)
    {
        pos = telldir(d);
        errno = 0;
        e = readdir(d);
        if (!e)
            break;
        if (pos < DOTS)
            check(strcmp(e->d_name, pos ? ".." : ".") == 0
                && e->d_type == DT_DIR, test,
                "position %ld gave \"%s\" type %d", pos, e->d_name, e->d_type);
        else
        {
            check(strcmp(e->d_name, ".") && strcmp(e->d_name, ".."), test,
                "\"%s\" at position %ld", e->d_name, pos);
            names_add(out, e->d_name);
        }
        check(e->d_off == telldir(d) && telldir(d) == pos + 1, test,
            "d_off %ld telldir %ld after position %ld", (long)e->d_off,
            telldir(d), pos);
        check(e->d_ino != 0, test, "d_ino 0 for %s", e->d_name);
        i++;
    }
    check(errno == 0, test, "end of directory set errno %d", errno);
    pos = telldir(d);
    errno = 0;
    check(readdir(d) == NULL && errno == 0 && telldir(d) == pos, test,
        "a read past the end returned an entry, errno %d or moved", errno);
    return i;
}

static int list_dir(const char *path, struct names *out, const char *test)
{
    DIR *d = opendir(path);
    int n;

    if (!d)
    {
        check(0, test, "opendir(%s): %s", path, strerror(errno));
        return -1;
    }
    n = drain(d, out, test);
    check(closedir(d) == 0, test, "closedir: %s", strerror(errno));
    return n;
}

/* Every name of expect exactly once in got, and nothing else */
static void same_set(const struct names *expect, struct names *got,
    const char *test)
{
    int i, seen[MAXN] = { 0 }, k;

    for (i = 0; i < got->n; i++)
    {
        k = names_find(expect, got->name[i]);
        check(k >= 0, test, "unexpected entry \"%s\"", got->name[i]);
        if (k >= 0 && ++seen[k] == 2)
            check(0, test, "\"%s\" returned twice", got->name[i]);
    }
    for (i = 0; i < expect->n; i++)
        check(seen[i] > 0, test, "\"%s\" missing", expect->name[i]);
}

static void many_names(struct names *l, int count)
{
    static const char fill[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMN";
    char name[128];
    int i;

    for (i = 0; i < count; i++)
    {
        snprintf(name, sizeof(name), "f%04d_%.*s", i, (i * 7) % 40, fill);
        names_add(l, name);
    }
}

static void fill_dir(const char *dir, struct names *l)
{
    int i;

    for (i = 0; i < l->n; i++)
        if (make_file(dir, l->name[i]) != 0)
            printf("create %s: %s\n", l->name[i], strerror(errno));
}

static void empty_dir(const char *dir)
{
    struct names l = { 0 };
    DIR *d;
    struct dirent *e;
    int i;

    /* Collect first: a removal during the listing is a test of its own */
    if ((d = opendir(dir)))
    {
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                names_add(&l, e->d_name);
        closedir(d);
    }
    for (i = 0; i < l.n; i++)
        remove_file(dir, l.name[i]);
    names_free(&l);
}

static void test_empty(void)
{
    char dir[1024];
    struct names got = { 0 };
    int before = failures, n;

    make_dir(dir, sizeof(dir), "empty");
    n = list_dir(dir, &got, "empty");
    check(n == DOTS && got.n == 0, "empty", "%d entries", n);
    names_free(&got);
    done("empty", before);
}

static void test_one(void)
{
    char dir[1024], sub[1024];
    struct names got = { 0 };
    struct dirent *e;
    int before = failures, n, files = 0, dirs = 0;
    DIR *d;

    make_dir(dir, sizeof(dir), "one");
    make_file(dir, "a");
    n = list_dir(dir, &got, "one");
    check(n == DOTS + 1 && got.n == 1 && !strcmp(got.name[0], "a"), "one",
        "%d entries, first \"%s\"", n, got.n ? got.name[0] : "");
    names_free(&got);

    path_of(sub, sizeof(sub), dir, "sub");
    mkdir(sub, 0755);
    d = opendir(dir);
    while (d && (e = readdir(d)))
    {
        if (!strcmp(e->d_name, "a"))
            files += e->d_type == DT_REG;
        if (!strcmp(e->d_name, "sub"))
            dirs += e->d_type == DT_DIR;
    }
    if (d)
        closedir(d);
    check(files == 1 && dirs == 1, "one", "d_type: file %d directory %d",
        files, dirs);
    rmdir(sub);
    done("one", before);
}

static void test_names(void)
{
    static const char *latin1[] =
    {
        "caf\xe9", "\xc4rger", "na\xefve", "\xdf\xe0\xe7\xf1\xfc", "x\xa0y"
    };
    char dir[1024], name[300];
    struct names expect = { 0 }, got = { 0 };
    int before = failures, i, k;
    static const int lengths[] = { 30, 100, 106, 107, 120, 200, 255 };

    make_dir(dir, sizeof(dir), "names");
    for (i = 0; i < 5; i++)
    {
        if (make_file(dir, latin1[i]) == 0)
            names_add(&expect, latin1[i]);
        else
            check(0, "names", "create latin-1 name %d: %s", i,
                strerror(errno));
    }
    for (k = 0; k < 7; k++)
    {
        memset(name, 'a' + k, lengths[k]);
        name[lengths[k]] = '\0';
        if (make_file(dir, name) == 0)
            names_add(&expect, name);
        else
            printf("note names: the handler refuses a %d-character name\n",
                lengths[k]);
    }
    names_sort(&expect);
    list_dir(dir, &got, "names");
    /* A handler that lists through a FileInfoBlock cuts names at 107
       characters; anything else must come back byte for byte */
    for (i = 0; i < got.n; i++)
    {
        size_t len = strlen(got.name[i]);

        if (names_find(&expect, got.name[i]) >= 0 || len < 100)
            continue;
        for (k = 0; k < expect.n; k++)
            if (strlen(expect.name[k]) > len
                && !strncmp(expect.name[k], got.name[i], len))
            {
                printf("note names: a %d-character name came back cut to %d\n",
                    (int)strlen(expect.name[k]), (int)len);
                free(got.name[i]);
                got.name[i] = strdup(expect.name[k]);
                break;
            }
    }
    same_set(&expect, &got, "names");
    names_free(&got);
    for (i = 0; i < expect.n; i++)
        remove_file(dir, expect.name[i]);
    names_free(&expect);
    done("names", before);
}

static char bigdir[1024];
static struct names big;

static void test_many(int count)
{
    struct names got = { 0 }, again = { 0 };
    int before = failures, n, i;
    ino_t ino[MAXN];
    struct dirent *e;
    DIR *d;

    make_dir(bigdir, sizeof(bigdir), "many");
    many_names(&big, count);
    fill_dir(bigdir, &big);
    names_sort(&big);
    n = list_dir(bigdir, &got, "many");
    check(n == DOTS + count, "many", "%d entries for %d files", n, count);
    same_set(&big, &got, "many");

    /* d_ino: the same for the same name */
    d = opendir(bigdir);
    for (i = 0; d && (e = readdir(d)) && i < MAXN; i++)
        ino[i] = e->d_ino;
    if (d)
        closedir(d);
    d = opendir(bigdir);
    for (i = 0; d && (e = readdir(d)) && i < MAXN; i++)
        check(ino[i] == e->d_ino, "many", "d_ino of %s changed", e->d_name);
    if (d)
        closedir(d);

    list_dir(bigdir, &again, "many");
    for (i = 0; i < got.n && i < again.n; i++)
        check(!strcmp(got.name[i], again.name[i]), "many",
            "order differs at %d", i);
    names_free(&got);
    names_free(&again);
    done("many", before);
}

static void test_rewind(void)
{
    struct names first = { 0 }, got = { 0 };
    struct dirent *e;
    int before = failures, i;
    DIR *d = opendir(bigdir);

    if (!d)
        { check(0, "rewind", "opendir: %s", strerror(errno)); return; }
    for (i = 0; i < 300 && (e = readdir(d)); i++)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            names_add(&first, e->d_name);
    rewinddir(d);
    check(telldir(d) == 0, "rewind", "telldir %ld after rewinddir", telldir(d));
    drain(d, &got, "rewind");
    check(got.n == big.n, "rewind", "%d entries after rewinddir", got.n);
    for (i = 0; i < first.n && i < got.n; i++)
        check(!strcmp(first.name[i], got.name[i]), "rewind",
            "entry %d differs after rewinddir", i);
    same_set(&big, &got, "rewind");
    /* rewinddir() at the end and at the start */
    rewinddir(d);
    rewinddir(d);
    names_free(&got);
    drain(d, &got, "rewind");
    check(got.n == big.n, "rewind", "%d entries after two rewinds", got.n);
    closedir(d);
    names_free(&first);
    names_free(&got);
    done("rewind", before);
}

static void test_seek(void)
{
    static long pos[MAXN + 3];
    static char *name[MAXN + 3];
    static const int probe[] = { 0, 1, 2, 3, 31, 32, 33, 34, 63, 64, 65, 66,
        100, 101, 500, 998, 999, 1000, 1001, 1002, 7, 2, 0 };
    struct dirent *e;
    int before = failures, n = 0, i, k;
    long t;
    DIR *d = opendir(bigdir);

    if (!d)
        { check(0, "seek", "opendir: %s", strerror(errno)); return; }
    for (;;)
    {
        pos[n] = telldir(d);
        if (!(e = readdir(d)) || n >= MAXN + 2)
            break;
        name[n++] = strdup(e->d_name);
    }
    for (k = 0; k < (int)(sizeof(probe) / sizeof(probe[0])); k++)
    {
        i = probe[k];
        if (i > n)
            continue;
        seekdir(d, pos[i]);
        check(telldir(d) == pos[i], "seek", "telldir %ld after seekdir(%ld)",
            telldir(d), pos[i]);
        e = readdir(d);
        if (i == n)
            check(e == NULL, "seek", "an entry after seeking to the end");
        else
            check(e && !strcmp(e->d_name, name[i]), "seek",
                "seekdir(%ld) gave \"%s\", expected \"%s\"", pos[i],
                e ? e->d_name : "(end)", name[i]);
    }
    /* Read ahead and come back inside one batch, then across batches */
    rewinddir(d);
    for (i = 0; i < 10; i++)
        readdir(d);
    t = telldir(d);
    for (i = 0; i < 5; i++)
        readdir(d);
    seekdir(d, t);
    for (i = 0; i < 5; i++)
    {
        e = readdir(d);
        check(e && !strcmp(e->d_name, name[10 + i]), "seek",
            "after a round trip entry %d is \"%s\"", 10 + i,
            e ? e->d_name : "(end)");
    }
    for (i = 0; i < 300 && readdir(d); i++)
        ;
    seekdir(d, t);
    e = readdir(d);
    check(e && !strcmp(e->d_name, name[10]), "seek",
        "after 300 entries the round trip gave \"%s\"", e ? e->d_name : "(end)");
    closedir(d);
    for (i = 0; i < n; i++)
        free(name[i]);
    done("seek", before);
}

static void test_close_midway(void)
{
    int before = failures, round, i;
    ULONG start, end;
    long delta;
    DIR *d;

    /* Warm up allocators and handler pools first */
    for (round = 0; round < 50; round++)
    {
        d = opendir(bigdir);
        for (i = 0; d && i < 100 && readdir(d); i++)
            ;
        if (d)
            closedir(d);
    }
    start = AvailMem(MEMF_ANY);
    for (round = 0; round < 2000; round++)
    {
        d = opendir(bigdir);
        if (!d)
        {
            check(0, "closedir", "opendir round %d: %s", round,
                strerror(errno));
            break;
        }
        for (i = 0; i < 100 + round % 50 && readdir(d); i++)
            ;
        if (round % 3 == 0)
            rewinddir(d);
        if (round % 5 == 0)
            seekdir(d, 40);
        check(closedir(d) == 0, "closedir", "round %d: %s", round,
            strerror(errno));
    }
    end = AvailMem(MEMF_ANY);
    delta = (long)start - (long)end;
    printf("note closedir: 2000 streams closed mid-way, %ld bytes less free\n",
        delta);
    check(delta < 32 * 1024, "closedir", "%ld bytes lost in 2000 streams",
        delta);
    done("closedir", before);
}

/* Entries removed and added while the stream reads; every entry present
   all the time must come exactly once, and none twice */
static void test_changes(void)
{
    char dir[1024], name[64];
    struct names stable = { 0 }, got = { 0 }, all = { 0 };
    struct dirent *e;
    int before = failures, i, k, n = 0;
    DIR *d;

    make_dir(dir, sizeof(dir), "changes");
    many_names(&all, 600);
    fill_dir(dir, &all);
    d = opendir(dir);
    if (!d)
        { check(0, "changes", "opendir: %s", strerror(errno)); return; }
    while ((e = readdir(d)))
    {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            names_add(&got, e->d_name);
        if (++n == 200)
        {
            /* Remove every third file, read or not, and add 100 new ones */
            for (i = 0; i < 600; i += 3)
                remove_file(dir, all.name[i]);
            for (i = 0; i < 100; i++)
            {
                snprintf(name, sizeof(name), "new%03d", i);
                make_file(dir, name);
            }
        }
    }
    closedir(d);
    for (i = 0; i < 600; i++)
        if (i % 3)
            names_add(&stable, all.name[i]);
    names_sort(&stable);
    names_sort(&got);
    for (i = 0; i + 1 < got.n; i++)
        check(strcmp(got.name[i], got.name[i + 1]), "changes",
            "\"%s\" returned twice", got.name[i]);
    for (i = 0; i < stable.n; i++)
    {
        k = names_find(&got, stable.name[i]);
        check(k >= 0, "changes", "\"%s\" missing", stable.name[i]);
    }
    printf("note changes: %d entries read, %d stable\n", got.n, stable.n);
    names_free(&got);
    empty_dir(dir);
    names_free(&all);
    names_free(&stable);
    done("changes", before);

    /* rm -r: remove each entry right after reading it */
    before = failures;
    many_names(&all, 600);
    fill_dir(dir, &all);
    names_sort(&all);
    d = opendir(dir);
    while (d && (e = readdir(d)))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        names_add(&got, e->d_name);
        check(remove_file(dir, e->d_name) == 0, "remove-while-reading",
            "unlink %s: %s", e->d_name, strerror(errno));
    }
    if (d)
        closedir(d);
    same_set(&all, &got, "remove-while-reading");
    names_free(&got);
    list_dir(dir, &got, "remove-while-reading");
    check(got.n == 0, "remove-while-reading", "%d entries left", got.n);
    names_free(&got);
    names_free(&all);
    rmdir(dir);
    done("remove-while-reading", before);
}

/* Other users of the stream's lock: fstat() of dirfd() and a second
   stream on a duplicate of the descriptor */
static void test_shared_lock(void)
{
    struct names a = { 0 }, b = { 0 };
    struct dirent *e;
    struct stat st;
    int before = failures, i, fd, live1 = 1, live2 = 1;
    DIR *d1, *d2;

    d1 = opendir(bigdir);
    if (!d1)
        { check(0, "shared-lock", "opendir: %s", strerror(errno)); return; }
    for (i = 0; (e = readdir(d1)); i++)
    {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            names_add(&a, e->d_name);
        if (i % 50 == 25)
            check(fstat(dirfd(d1), &st) == 0 && S_ISDIR(st.st_mode),
                "shared-lock", "fstat(dirfd()): %s", strerror(errno));
    }
    same_set(&big, &a, "shared-lock");
    names_free(&a);

    rewinddir(d1);
    fd = dup(dirfd(d1));
    d2 = fd >= 0 ? fdopendir(fd) : NULL;
    check(d2 != NULL, "shared-lock", "fdopendir(dup()): %s", strerror(errno));
    while (d2 && (live1 || live2))
    {
        for (i = 0; live1 && i < 7; i++)
        {
            if (!(e = readdir(d1)))
                live1 = 0;
            else if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                names_add(&a, e->d_name);
        }
        for (i = 0; live2 && i < 11; i++)
        {
            if (!(e = readdir(d2)))
                live2 = 0;
            else if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                names_add(&b, e->d_name);
        }
    }
    if (d2)
    {
        same_set(&big, &a, "shared-lock");
        same_set(&big, &b, "shared-lock");
        closedir(d2);
    }
    closedir(d1);
    names_free(&a);
    names_free(&b);
    done("shared-lock", before);
}

static void test_errors(void)
{
    char path[1024];
    int before = failures;

    path_of(path, sizeof(path), top, "missing");
    errno = 0;
    check(opendir(path) == NULL && errno == ENOENT, "errors",
        "opendir of a missing directory: errno %d", errno);
    path_of(path, sizeof(path), bigdir, big.name[0]);
    errno = 0;
    check(opendir(path) == NULL && errno == ENOTDIR, "errors",
        "opendir of a file: errno %d", errno);
    done("errors", before);
}

/* The verdict also goes to the debug console, for a harness that watches it */
static void debug_line(const char *text)
{
    while (*text)
        RawPutChar(*text++);
    RawPutChar('\n');
}

/* A measurement goes to both */
static void report(const char *text)
{
    char line[300];

    printf("%s\n", text);
    snprintf(line, sizeof(line), "readdir_batch %s", text);
    debug_line(line);
}

/* Calls of this task into dos.library while a listing runs */
static struct Task *self;
static APTR old_exnext, old_exall, old_examine;
static ULONG count_exnext, count_exall, count_examine;

AROS_LH2(LONG, CountExNext,
    AROS_LHA(BPTR, lock, D1),
    AROS_LHA(struct FileInfoBlock *, fib, D2),
    struct DosLibrary *, DOSBase, 18, Count)
{
    AROS_LIBFUNC_INIT
    if (FindTask(NULL) == self)
        count_exnext++;
    return AROS_CALL2(LONG, old_exnext,
        AROS_LCA(BPTR, lock, D1),
        AROS_LCA(struct FileInfoBlock *, fib, D2),
        struct DosLibrary *, DOSBase);
    AROS_LIBFUNC_EXIT
}

AROS_LH2(LONG, CountExamine,
    AROS_LHA(BPTR, lock, D1),
    AROS_LHA(struct FileInfoBlock *, fib, D2),
    struct DosLibrary *, DOSBase, 17, Count)
{
    AROS_LIBFUNC_INIT
    if (FindTask(NULL) == self)
        count_examine++;
    return AROS_CALL2(LONG, old_examine,
        AROS_LCA(BPTR, lock, D1),
        AROS_LCA(struct FileInfoBlock *, fib, D2),
        struct DosLibrary *, DOSBase);
    AROS_LIBFUNC_EXIT
}

AROS_LH5(BOOL, CountExAll,
    AROS_LHA(BPTR, lock, D1),
    AROS_LHA(struct ExAllData *, buffer, D2),
    AROS_LHA(LONG, size, D3),
    AROS_LHA(LONG, data, D4),
    AROS_LHA(struct ExAllControl *, control, D5),
    struct DosLibrary *, DOSBase, 72, Count)
{
    AROS_LIBFUNC_INIT
    if (FindTask(NULL) == self)
        count_exall++;
    return AROS_CALL5(BOOL, old_exall,
        AROS_LCA(BPTR, lock, D1),
        AROS_LCA(struct ExAllData *, buffer, D2),
        AROS_LCA(LONG, size, D3),
        AROS_LCA(LONG, data, D4),
        AROS_LCA(struct ExAllControl *, control, D5),
        struct DosLibrary *, DOSBase);
    AROS_LIBFUNC_EXIT
}

static double now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return x < y ? -1 : x > y;
}

static void measure(int rounds)
{
    char line[200];
    double t[200];
    struct dirent *e;
    int r, n = 0;
    DIR *d;

    if (rounds > 200)
        rounds = 200;
    self = FindTask(NULL);
    Forbid();
    old_exnext = SetFunction((struct Library *)DOSBase, -18 * LIB_VECTSIZE,
        AROS_SLIB_ENTRY(CountExNext, Count, 18));
    old_examine = SetFunction((struct Library *)DOSBase, -17 * LIB_VECTSIZE,
        AROS_SLIB_ENTRY(CountExamine, Count, 17));
    old_exall = SetFunction((struct Library *)DOSBase, -72 * LIB_VECTSIZE,
        AROS_SLIB_ENTRY(CountExAll, Count, 72));
    Permit();

    d = opendir(bigdir);
    while (d && readdir(d))
        n++;
    if (d)
        closedir(d);
    snprintf(line, sizeof(line), "calls: %d entries, Examine %lu, ExNext "
        "%lu, ExAll %lu", n, (unsigned long)count_examine,
        (unsigned long)count_exnext, (unsigned long)count_exall);
    report(line);

    Forbid();
    SetFunction((struct Library *)DOSBase, -18 * LIB_VECTSIZE, old_exnext);
    SetFunction((struct Library *)DOSBase, -17 * LIB_VECTSIZE, old_examine);
    SetFunction((struct Library *)DOSBase, -72 * LIB_VECTSIZE, old_exall);
    Permit();

    for (r = 0; r <= rounds; r++)
    {
        double start = now_us();

        d = opendir(bigdir);
        while (d && (e = readdir(d)))
            ;
        if (d)
            closedir(d);
        if (r)
            t[r - 1] = now_us() - start;
    }
    qsort(t, rounds, sizeof(double), cmp_double);
    snprintf(line, sizeof(line), "time: %d entries, median %.0f us, min %.0f "
        "us, max %.0f us over %d listings", n, t[rounds / 2], t[0],
        t[rounds - 1], rounds);
    report(line);

    /* What a readdir() call costs without an entry: the stream is at its
       end, so no packet is sent */
    d = opendir(bigdir);
    if (d)
    {
        double start;

        while (readdir(d))
            ;
        start = now_us();
        for (r = 0; r < 10000; r++)
            readdir(d);
        snprintf(line, sizeof(line), "readdir() at the end: %.2f us a call",
            (now_us() - start) / 10000);
        report(line);
        start = now_us();
        for (r = 0; r < 10000; r++)
            telldir(d);
        snprintf(line, sizeof(line), "telldir(): %.2f us a call",
            (now_us() - start) / 10000);
        report(line);
        closedir(d);
    }

#if !DOTS
    /* The same directory through dos.library alone: what the handler
       costs, apart from readdir() */
    {
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        struct ExAllControl *eac = AllocDosObject(DOS_EXALLCONTROL, NULL);
        struct ExAllData *buf = malloc(4096);
        double te[200], tn[200];
        BPTR lock;
        BOOL more;
        int ne = 0, nn = 0;

        for (r = 0; fib && eac && buf && r <= rounds; r++)
        {
            double start = now_us();

            ne = 0;
            lock = Lock(bigdir, SHARED_LOCK);
            eac->eac_LastKey = 0;
            do
            {
                more = ExAll(lock, buf, 4096, ED_DATE, eac);
                ne += eac->eac_Entries;
            }
            while (more);
            UnLock(lock);
            if (r)
                te[r - 1] = now_us() - start;

            start = now_us();
            nn = 0;
            lock = Lock(bigdir, SHARED_LOCK);
            if (lock && Examine(lock, fib))
                while (ExNext(lock, fib))
                    nn++;
            UnLock(lock);
            if (r)
                tn[r - 1] = now_us() - start;
        }
        if (fib && eac && buf && rounds > 0)
        {
            qsort(te, rounds, sizeof(double), cmp_double);
            qsort(tn, rounds, sizeof(double), cmp_double);
            snprintf(line, sizeof(line), "dos: ExAll %d entries median %.0f us "
                "min %.0f us; ExNext %d entries median %.0f us min %.0f us",
                ne, te[rounds / 2], te[0], nn, tn[rounds / 2], tn[0]);
            report(line);
        }
        free(buf);
        if (eac)
            FreeDosObject(DOS_EXALLCONTROL, eac);
        if (fib)
            FreeDosObject(DOS_FIB, fib);
    }
#endif
}


/* Which test runs, on the debug console: a hang names its test */
static const char *step_base;
static void step(const char *test)
{
    char line[1100];

    snprintf(line, sizeof(line), "readdir_batch %s %s step %s", step_base,
        DOTS ? "POSIX" : "AmigaDOS", test);
    debug_line(line);
}

int main(int argc, char **argv)
{
    const char *base = argc > 1 ? argv[1] : DEFAULT_BASE;
    int count = argc > 2 ? atoi(argv[2]) : 1000;
    int rounds = argc > 3 ? atoi(argv[3]) : 20;
    /* "measure": the listing figures only, for a library that would not
       get through the other tests */
    int only_measure = argc > 4 && !strcmp(argv[4], "measure");
    char name[64];

    if (count < 1 || count > MAXN - 8)
        count = 1000;
    step_base = base;
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(name, sizeof(name), "rdbatch%lx%s", (unsigned long)FindTask(NULL),
        DOTS ? "p" : "a");
    path_of(top, sizeof(top), base, name);
    if (mkdir(top, 0755) != 0)
    {
        printf("mkdir %s: %s\nreaddir_batch result=FAIL\n", top,
            strerror(errno));
        return 20;
    }
    printf("readdir_batch in %s, %d entries, %s paths\n", top, count,
        DOTS ? "POSIX" : "AmigaDOS");

    if (!only_measure)
    {
        step("empty");
        test_empty();
        step("one");
        test_one();
        step("names");
        test_names();
    }
    step("many");
    test_many(count);
    if (!only_measure)
    {
        step("rewind");
        test_rewind();
        step("seek");
        test_seek();
        step("closedir");
        test_close_midway();
        step("shared-lock");
        test_shared_lock();
        step("errors");
        test_errors();
        step("changes");
        test_changes();
    }
    step("measure");
    measure(rounds);

    /* Clean up */
    empty_dir(bigdir);
    rmdir(bigdir);
    {
        char path[1024];

        path_of(path, sizeof(path), top, "one");
        empty_dir(path);
        rmdir(path);
        path_of(path, sizeof(path), top, "names");
        rmdir(path);
        path_of(path, sizeof(path), top, "empty");
        rmdir(path);
        path_of(path, sizeof(path), top, "changes");
        empty_dir(path);
        rmdir(path);
    }
    if (rmdir(top) != 0)
        printf("note: %s not removed: %s\n", top, strerror(errno));
    names_free(&big);

    printf("readdir_batch %d passed, %d failures\n", passes, failures);
    printf("readdir_batch result=%s\n", failures ? "FAIL" : "PASS");
    {
        char line[1200];

        snprintf(line, sizeof(line), "readdir_batch %s %s paths: %d passed, "
            "%d failures, result=%s", base, DOTS ? "POSIX" : "AmigaDOS",
            passes, failures, failures ? "FAIL" : "PASS");
        debug_line(line);
    }
    return failures ? 10 : 0;
}
