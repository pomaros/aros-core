/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    CUnit tests for descriptor numbers above 64. The numbers are
    system-wide: once other programs hold many files, a program's first
    socket gets a high one. With 300 descriptors held:
    - an fd_set has room for the number, FD_SET() writes inside it;
    - WaitSelect() reports a datagram on such a socket;
    - gethostbyname() gets its answer through such a socket.
    Usage:  cunit-net-highfd
*/

#define __CONFIG_ROADSHOW__     /* AddDomainNameServer() */
#include "socktest.h"
#include "dnstest.h"

#define HELD    300

struct Library *SocketBase = NULL;

static int held[HELD], nheld;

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
    len = st_loopback(family, &dst, port);
    CU_ASSERT_EQUAL(sock_wait(r, 0, 0), 0);
    CU_ASSERT_EQUAL(sendto(s, "x", 1, 0, (struct sockaddr *)&dst, len), 1);
    CU_ASSERT_EQUAL(sock_wait(r, 0, 2), 1);
    CU_ASSERT_EQUAL(recv(r, &c, 1, 0), 1);
    CU_ASSERT_EQUAL(c, 'x');
    CloseSocket(s);
    CloseSocket(r);
}

static void testRESOLVE(void)
{
    CU_ASSERT_EQUAL(dns_lookup("one.rdnss.test"), 77);
}

int main(int argc, char **argv)
{
    CU_pSuite p;
    int dns, ok;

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
    /* the server's own sockets are numbered before ours are held */
    dns = dns_start(argv[0]) && AddDomainNameServer("127.0.0.1") == 0;
    while (nheld < HELD && (held[nheld] = socket(AF_INET, SOCK_DGRAM, 0)) >= 0)
        nheld++;
    if (nheld < HELD) {
        printf("only %d of %d sockets\n", nheld, HELD);
        return 20;
    }
    if (!dns)
        printf("SKIP RESOLVE: port 53 is taken or no server could be added\n");
    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("HighDescriptors_Suite", init_suite, clean_suite);
    ok = p != NULL && CU_add_test(p, "ROOM", testROOM) != NULL
        && CU_add_test(p, "SELECT", testSELECT) != NULL
        && (!dns || CU_add_test(p, "RESOLVE", testRESOLVE) != NULL);
    if (ok) {
        CU_basic_set_mode(CU_BRM_VERBOSE);
        CU_basic_run_tests();
        ok = CU_get_number_of_failures() == 0;
    }
    CU_cleanup_registry();
    while (nheld > 0)
        CloseSocket(held[--nheld]);
    if (dns) {
        RemoveDomainNameServer("127.0.0.1");
        dns_stop();
    }
    CloseLibrary(SocketBase);
    return ok ? 0 : 20;
}
