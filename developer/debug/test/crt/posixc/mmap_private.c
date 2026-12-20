/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#define _LARGEFILE64_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { int e = errno; \
    printf("MMAP FAIL line %d errno %d %s\n", __LINE__, e, #expr); return 1; } } while (0)
#define RW (PROT_READ | PROT_WRITE)
#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)
#define P 4096

static void *worker(void *data)
{
    volatile unsigned char *p = data;
    if (mprotect(data, P, RW)) return (void *)1;
    *p = 71;
    return NULL;
}

static int anonymous(void)
{
    size_t size = sizeof(size_t) > 4 ? (size_t)UINT64_C(0x100010000) : 16 * P;
    unsigned char *p, *q;
    pthread_t thread;
    void *result;
    CHECK(sysconf(_SC_PAGESIZE) == P);
    p = mmap(NULL, size, PROT_NONE, ANON | MAP_NORESERVE, -1, 0);
    CHECK(p != MAP_FAILED);
    q = p + size - 2 * P;
    CHECK(!mprotect(q, P + 1, RW) && !*q && !q[P]);
    q[0] = 42;
    q[P] = 99;
    CHECK(!mprotect(q, P, PROT_NONE));
    CHECK(!mprotect(q, P, PROT_READ) && q[0] == 42);
    CHECK(!mprotect(q, P, RW));
    CHECK(!posix_madvise(q, P, POSIX_MADV_DONTNEED) && q[0] == 42);
    CHECK(mmap(q, P, PROT_NONE, ANON | MAP_FIXED, -1, 0) == q);
    CHECK(!mprotect(q, P, RW) && !*q && q[P] == 99);
    CHECK(!madvise(q + P, P, MADV_DONTNEED) && !q[P]);
    CHECK(!mlock(q, P) && !munlock(q, P));
    CHECK(!pthread_create(&thread, NULL, worker, p));
    CHECK(!pthread_join(thread, &result) && !result && *p == 71);
    CHECK(!munmap(p + P, 1));
    CHECK(mprotect(p, 3 * P, PROT_READ) < 0 && errno == ENOMEM);
    CHECK(mmap(p, 2 * P, RW, ANON | MAP_FIXED, -1, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(*p == 71);
    CHECK(mprotect(p + 1, P, RW) < 0 && errno == EINVAL);
    CHECK(mprotect(p, P, RW | PROT_EXEC) < 0 && errno == EACCES);
    CHECK(!munmap(p, size));
    CHECK(mmap(NULL, 0, RW, ANON, -1, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(NULL, SIZE_MAX, RW, ANON, -1, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(NULL, P, RW, MAP_SHARED | MAP_ANON, -1, 0) == MAP_FAILED && errno == ENOTSUP);
    puts("MMAP anonymous PASS");
    return 0;
}

static int file_test(const char *path)
{
    char *p, *a;
    char buf[6], pad[P] = {0};
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, pad, P) == P && write(fd, "hello", 5) == 5);
    CHECK(lseek(fd, 3, SEEK_SET) == 3);
    CHECK(mmap(NULL, P, RW, MAP_PRIVATE, fd, 5) == MAP_FAILED && errno == EINVAL);
    p = mmap64(NULL, P, RW, MAP_PRIVATE, fd, P);
    CHECK(p != MAP_FAILED && !memcmp(p, "hello", 6) && !p[P-1]);
    CHECK(lseek(fd, 0, SEEK_CUR) == 3);
    p[0] = 'x';
    CHECK(!msync(p, P, MS_SYNC));
    CHECK(lseek(fd, P, SEEK_SET) == P && read(fd, buf, 5) == 5 && !memcmp(buf, "hello", 5));
    a = mmap(NULL, P, PROT_NONE, ANON, -1, 0);
    CHECK(a != MAP_FAILED && mmap(a, P, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, P) == a);
    CHECK(!close(fd) && !unlink(path));
    CHECK(!memcmp(p, "xello", 6) && !memcmp(a, "hello", 6));
    CHECK(!munmap(a, P) && !munmap(p, P));
    puts("MMAP file PASS");
    return 0;
}

/* Pass a fresh file name on a disposable sparse, 64-bit volume to
 * exercise the upper offset bits without allocating a dense 4 GiB file. */
static int sparse_test(const char *path)
{
    const int64_t at = INT64_C(0x100001000);
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, "orig", 4) == 4);
    CHECK(pwrite64(fd, "low!", 4, P) == 4);
    CHECK(pwrite64(fd, "high", 4, at) == 4);
    CHECK(!fdatasync(fd));
    char *p = mmap64(NULL, 2 * P, RW, MAP_PRIVATE, fd, at - P);
    CHECK(p != MAP_FAILED && !p[P - 1] && !p[2 * P - 1]);
    CHECK(!memcmp(p + P, "high", 5) && lseek(fd, 0, SEEK_CUR) == 4);
    CHECK(pwrite64(fd, "over", 4, at) == 4);
    CHECK(!memcmp(p + P, "high", 5));
    CHECK(mmap64(p + P, P, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, P) == p + P);
    CHECK(!close(fd) && !unlink(path));
    CHECK(!memcmp(p + P, "low!", 5));
    CHECK(!munmap(p, 2 * P));
    puts("MMAP wide PASS");
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 1 || argc == 2);
    if (anonymous() || file_test(argc == 2 ? argv[1] : "T:mmap-private-test"))
        return 1;
    if (argc == 2 && sparse_test(argv[1])) return 1;
#ifdef __aarch64__
    uint32_t *p = mmap(NULL, P, RW, ANON, -1, 0);
    CHECK(p != MAP_FAILED);
    for (int i = 0; i < 2; ++i) {
        CHECK(!mprotect(p, P, RW));
        p[0] = 0x52800540 + (i << 5); /* mov w0, #42 or #43 */
        p[1] = 0xd65f03c0;            /* ret */
        CHECK(!mprotect(p, P, PROT_READ | PROT_EXEC));
        CHECK(((int (*)(void))p)() == 42 + i);
    }
    CHECK(!munmap(p, P));
    puts("MMAP executable PASS");
#endif
    puts("MMAP PASS");
    return 0;
}
