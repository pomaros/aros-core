/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    CUnit tests for descriptor numbers above 64. The numbers are
    system-wide: once other programs hold many files, a program's first
    socket gets a high one. With 300 descriptors held:
    - an fd_set has room for the number, FD_SET() writes inside it (ROOM);
    - WaitSelect() reports a datagram on such a socket (SELECT);
    - gethostbyname() gets its answer through such a socket (RESOLVE).
    A number of FD_SETSIZE or more has no bit in an fd_set:
    - WaitSelect() takes a set of the words that number needs, and reads
      and writes no more than those (SELECTHIGH, on a socket given such a
      number with Dup2Socket(): no low number is held for it);
    - gethostbyname() gets its answer through such a socket (RESOLVEHIGH;
      RESOLVE asks the same server through a low number, so a failure of
      this one alone is the number's). The resolver's socket takes the
      lowest free number, so the program holds every free one below
      FD_SETSIZE for as long as this test runs, and every other program's
      new descriptor is as high meanwhile: for a machine at rest.
    The look-ups are answered by the test's own server, or by a server the
    machine asks before it, which does not know the names: its "no such
    name" has come back through the resolver's socket as well.
    Where other programs hold so many descriptors that the 300 do not all
    fit in an fd_set, ROOM and SELECT are left out; where the numbers are
    too high for the fd_sets the test's server waits with and is started
    with (dnstest.h), so are RESOLVE and RESOLVEHIGH, unless another
    server answers.
    Usage:  cunit-net-highfd
*/

#define __CONFIG_ROADSHOW__     /* AddDomainNameServer() */
#include "socktest.h"
#include "dnstest.h"

#define HELD    300
/* ... and room for every number below FD_SETSIZE */
#define MAXHELD (HELD + FD_SETSIZE)
#define GUARD   0x5aa5a55a
/* numbers the test's server and other programs may take while it starts */
#define SPARE   16
/* the bit of fd in its word of a set: a set of more words than an fd_set
   declares is indexed by word, not with FD_SET() */
#define FDBIT(fd)   ((fd_mask)((ULONG)1 << ((fd) % NFDBITS)))

struct Library *SocketBase = NULL;

static int held[MAXHELD], nheld;

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

static void testROOM(void)
{
    struct { ULONG before; fd_set set; ULONG after; } g;
    int fd = held[nheld - 1];

    CU_ASSERT_FATAL(fd >= HELD);
    CU_ASSERT_FATAL(fd < FD_SETSIZE);
    g.before = g.after = 0x5aa5a55aUL;
    FD_ZERO(&g.set);
    FD_SET(fd, &g.set);
    CU_ASSERT(FD_ISSET(fd, &g.set));
    CU_ASSERT((char *)&g.set.fds_bits[fd / NFDBITS] < (char *)(&g.set + 1));
    CU_ASSERT(g.before == 0x5aa5a55aUL && g.after == 0x5aa5a55aUL);
}

static void testSELECT(void)
{
    struct sockaddr_storage dst;
    unsigned short port;
    socklen_t len;
    int family = st_any_family(), r, s;
    char c = 0;

    r = st_bound(family, SOCK_DGRAM, &port);
    s = socket(family, SOCK_DGRAM, 0);
    CU_ASSERT_FATAL(r > 64 && s > 64);
    CU_ASSERT_FATAL(r < FD_SETSIZE);    /* sock_wait() has an fd_set */
    len = st_loopback(family, &dst, port);
    CU_ASSERT_EQUAL(sock_wait(r, 0, 0), 0);
    CU_ASSERT_EQUAL(sendto(s, "x", 1, 0, (struct sockaddr *)&dst, len), 1);
    CU_ASSERT_EQUAL(sock_wait(r, 0, 2), 1);
    CU_ASSERT_EQUAL(recv(r, &c, 1, 0), 1);
    CU_ASSERT_EQUAL(c, 'x');
    CloseSocket(s);
    CloseSocket(r);
}

/* The number the next socket gets, -1 if there is none to be had. */
static int next_number(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);

    if (s >= 0)
        CloseSocket(s);
    return s;
}

/* Whether a look-up of name got a reply: the address of the test's server
 * (its last octet), or "no such name" from a server the machine asks before
 * that one. A look-up the resolver gives up - refused, no memory, no reply
 * in time - ends in TRY_AGAIN; h_errno is cleared first, so that what it
 * says afterwards is this look-up's. */
static int answered(const char *name, int last)
{
    int n;

    h_errno = 0;
    n = dns_lookup(name);
    return n == last || (n == 0 && h_errno == HOST_NOT_FOUND);
}

static void testRESOLVE(void)
{
    CU_ASSERT(answered("one.rdnss.test", 77));
}

/* A datagram socket numbered FD_SETSIZE or more: sockets take the lowest
 * free number, so every lower one that is free is taken first, and held.
 * -1 if there is none to be had. */
static int high_socket(int family)
{
    int s;

    while ((s = socket(family, SOCK_DGRAM, 0)) >= 0 && s < FD_SETSIZE) {
        if (nheld == MAXHELD) {
            CloseSocket(s);
            return -1;
        }
        held[nheld++] = s;
    }
    return s;
}

/* A number of FD_SETSIZE or more for the socket fd, which is closed: fd
 * itself if it is one, else the first such number that is free and above
 * the ones held (Dup2Socket() closes a number the program has, and fails
 * on one another program has). -1 if fd is none or no number is found. */
static int high_dup(int fd)
{
    int n = FD_SETSIZE, i, d = -1;

    if (fd < 0 || fd >= FD_SETSIZE)
        return fd;
    for (i = 0; i < nheld; i++)
        if (held[i] >= n)
            n = held[i] + 1;
    for (i = 0; d < 0 && i < 8 * FD_SETSIZE; i++)
        d = Dup2Socket(fd, n + i);
    CloseSocket(fd);
    return d;
}

/* WaitSelect() for fd to be readable within secs, with a set of the words
 * its number needs and one word after them that is not the set's. What
 * WaitSelect() returns; -2 if the set does not say the same (the bit set
 * with 1, clear with 0) or the word after it changed, -3 without memory. */
static int high_wait(int fd, int secs)
{
    int words = howmany(fd + 1, NFDBITS), n;
    fd_mask *bits = AllocVec((words + 1) * sizeof(fd_mask), MEMF_ANY | MEMF_CLEAR);
    struct timeval tv;

    if (bits == NULL)
        return -3;
    bits[words] = GUARD;
    bits[fd / NFDBITS] = FDBIT(fd);
    tv.tv_sec = secs;
    tv.tv_usec = 0;
    n = WaitSelect(fd + 1, (fd_set *)bits, NULL, NULL, &tv, NULL);
    if (bits[words] != GUARD ||
            (n >= 0 && (n == 1) != ((bits[fd / NFDBITS] & FDBIT(fd)) != 0)))
        n = -2;
    FreeVec(bits);
    return n;
}

static void testSELECTHIGH(void)
{
    struct sockaddr_storage a;
    socklen_t len;
    int family = st_any_family(), r, s;
    char c = 0;

    r = high_dup(socket(family, SOCK_DGRAM, 0));
    s = socket(family, SOCK_DGRAM, 0);
    CU_ASSERT_FATAL(r >= FD_SETSIZE && s >= 0);
    len = st_loopback(family, &a, 0);
    CU_ASSERT_EQUAL_FATAL(bind(r, (struct sockaddr *)&a, len), 0);
    len = sizeof(a);
    CU_ASSERT_EQUAL_FATAL(getsockname(r, (struct sockaddr *)&a, &len), 0);
    CU_ASSERT_EQUAL(high_wait(r, 0), 0);
    CU_ASSERT_EQUAL(sendto(s, "x", 1, 0, (struct sockaddr *)&a, len), 1);
    CU_ASSERT_EQUAL(high_wait(r, 2), 1);
    /* not to wait for ever for a datagram that was not reported */
    CU_ASSERT_EQUAL(recv(r, &c, 1, MSG_DONTWAIT), 1);
    CU_ASSERT_EQUAL(c, 'x');
    CloseSocket(s);
    CloseSocket(r);
}

static void testRESOLVEHIGH(void)
{
    int first = nheld, tries, n, s, got = 1, high = 0;

    /* The resolver's socket takes the lowest free number: FD_SETSIZE or
       more when no lower one is free before the look-up and none has
       become free by its end. Asked again until that is so, but not after
       a look-up without a reply: each of those keeps the low numbers for
       as long as the resolver waits. */
    for (tries = 0; tries < 8 && got && !high; tries++) {
        s = high_socket(AF_INET);
        if (s < 0)
            break;
        CloseSocket(s);
        got = answered("two.rdnss.test", 78);
        n = nheld;
        s = high_socket(AF_INET);
        high = s >= FD_SETSIZE && nheld == n;
        if (s >= 0)
            CloseSocket(s);
    }
    /* the low numbers are given back before the test can end */
    while (nheld > first)
        CloseSocket(held[--nheld]);
    CU_ASSERT(got);
    CU_ASSERT(high);
}

int main(int argc, char **argv)
{
    CU_pSuite p;
    const char *nodns = NULL;
    int served = 0, added = 0, plain, ok;

    if (argc > 1 && strcmp(argv[1], "--serve") == 0)
        return dns_serve();
    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library 4 not available - skipping HIGHFD tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-highfd", ST_V4)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    /* The test's server, unless another one answers before it would. Its
       own sockets are numbered before ours are held; it waits on them with
       an fd_set, and so does dns_start() for its first answer: the numbers
       have to fit one. */
    if (!dns_other_server()) {
        if (next_number() + SPARE >= FD_SETSIZE)
            nodns = "no server answers, and the numbers are too high for the test's own";
        else if (!(served = dns_start(argv[0])) ||
                 !(added = AddDomainNameServer("127.0.0.1") == 0))
            nodns = "port 53 is taken or no server could be added";
    }
    while (nheld < HELD && (held[nheld] = socket(AF_INET, SOCK_DGRAM, 0)) >= 0)
        nheld++;
    if (nheld < HELD) {
        printf("only %d of %d sockets\n", nheld, HELD);
        return 20;
    }
    /* ROOM and SELECT put a held number and the next one in an fd_set */
    plain = held[nheld - 1] < FD_SETSIZE && next_number() < FD_SETSIZE;
    if (!plain) {
        printf("SKIP ROOM: the numbers held are past an fd_set already\n");
        printf("SKIP SELECT: the numbers held are past an fd_set already\n");
    }
    if (nodns != NULL) {
        printf("SKIP RESOLVE: %s\n", nodns);
        printf("SKIP RESOLVEHIGH: %s\n", nodns);
    }
    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("HighDescriptors_Suite", init_suite, clean_suite);
    ok = p != NULL && (!plain || CU_add_test(p, "ROOM", testROOM) != NULL)
        && (!plain || CU_add_test(p, "SELECT", testSELECT) != NULL)
        && (nodns != NULL || CU_add_test(p, "RESOLVE", testRESOLVE) != NULL)
        && CU_add_test(p, "SELECTHIGH", testSELECTHIGH) != NULL
        && (nodns != NULL || CU_add_test(p, "RESOLVEHIGH", testRESOLVEHIGH) != NULL);
    if (ok) {
        CU_basic_set_mode(CU_BRM_VERBOSE);
        CU_basic_run_tests();
        ok = CU_get_number_of_failures() == 0;
    }
    CU_cleanup_registry();
    while (nheld > 0)
        CloseSocket(held[--nheld]);
    if (added)
        RemoveDomainNameServer("127.0.0.1");
    if (served)
        dns_stop();
    CloseLibrary(SocketBase);
    return ok ? 0 : 20;
}
