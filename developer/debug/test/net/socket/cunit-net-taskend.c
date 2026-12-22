/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    CUnit tests for a program that ends without closing bsdsocket.library:
    the stack closes its sockets when its task ends.
    - its UDP port is free again, though it opened the library twice;
    - its peer reads the end of the connection;
    - SO_LINGER does not hold the end of the task up;
    - no descriptor number is lost over many such programs.
    Usage:  cunit-net-taskend
*/

#include "socktest.h"
#include <proto/dos.h>
#include <dos/dostags.h>
#include <stdlib.h>
#include <time.h>

#define ROUNDS  20

struct Library *SocketBase = NULL;

static const char *progname;

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

/* The program that ends: sockets open, library open. */
static int leave(const char *how, int port)
{
    struct sockaddr_storage dst;
    struct linger l = { 1, 30 };
    int family, s;
    socklen_t len;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL || OpenLibrary("bsdsocket.library", 4) != SocketBase)
        return 20;
    family = st_any_family();
    if (strcmp(how, "udp") == 0) {
        s = socket(family, SOCK_DGRAM, 0);
        len = st_wildcard(family, &dst, htons(port));
        return s >= 0 && bind(s, (struct sockaddr *)&dst, len) == 0 ? 0 : 20;
    }
    s = socket(family, SOCK_STREAM, 0);
    len = st_loopback(family, &dst, htons(port));
    if (s < 0 || connect(s, (struct sockaddr *)&dst, len) != 0)
        return 20;
    if (strcmp(how, "linger") == 0) {
        static char fill[4096];
        LONG on = 1;

        setsockopt(s, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
        /* more than the peer, which does not read, has room for */
        IoctlSocket(s, FIONBIO, (char *)&on);
        while (send(s, fill, sizeof(fill), 0) > 0)
            ;
    }
    return 0;
}

/* Runs this program again as the one that ends; its return code. */
static int run(const char *how, int port)
{
    char cmd[300];
    BPTR in, out;
    LONG rc;

    cmd[0] = '"';
    if (!NameFromLock(GetProgramDir(), cmd + 1, sizeof(cmd) - 40) ||
            !AddPart(cmd + 1, FilePart((STRPTR)progname), sizeof(cmd) - 40))
        return -1;
    sprintf(cmd + strlen(cmd), "\" --leave %s %d", how, port);
    in = Open("NIL:", MODE_OLDFILE);
    out = Open("NIL:", MODE_NEWFILE);
    rc = SystemTags(cmd, SYS_Input, in, SYS_Output, out, TAG_DONE);
    Close(in);
    Close(out);
    return rc;
}

/* Binds port, which the ended program had: the shell that ran it may end a
 * moment after SystemTags() returns. */
static int bind_again(int port)
{
    struct sockaddr_storage a;
    int family = st_any_family(), i, s, ok = 0;
    socklen_t len = st_wildcard(family, &a, htons(port));

    s = socket(family, SOCK_DGRAM, 0);
    for (i = 0; i < 50 && !ok; i++) {
        ok = bind(s, (struct sockaddr *)&a, len) == 0;
        if (!ok)
            Delay(1);
    }
    CloseSocket(s);
    return ok;
}

static int free_port(void)
{
    unsigned short port;
    int s = st_bound(st_any_family(), SOCK_DGRAM, &port);

    CloseSocket(s);
    return ntohs(port);
}

static int listener(unsigned short *port)
{
    int s = st_bound(st_any_family(), SOCK_STREAM, port);

    CU_ASSERT_FATAL(s >= 0);
    CU_ASSERT_EQUAL_FATAL(listen(s, 5), 0);
    return s;
}

static void testUDP(void)
{
    int port = free_port();

    CU_ASSERT_EQUAL_FATAL(run("udp", port), 0);
    CU_ASSERT(bind_again(port));
}

static void testPEER(void)
{
    unsigned short port;
    int l = listener(&port), s;
    char c;

    CU_ASSERT_EQUAL_FATAL(run("tcp", ntohs(port)), 0);
    CU_ASSERT_EQUAL_FATAL(sock_wait(l, 0, 5), 1);
    s = accept(l, NULL, NULL);
    CU_ASSERT_FATAL(s >= 0);
    /* fatal: recv() would wait for ever */
    CU_ASSERT_EQUAL_FATAL(sock_wait(s, 0, 5), 1);
    CU_ASSERT_EQUAL(recv(s, &c, 1, 0), 0);
    CloseSocket(s);
    CloseSocket(l);
}

static void testLINGER(void)
{
    unsigned short port;
    int l = listener(&port);
    time_t start = time(NULL);

    CU_ASSERT_EQUAL(run("linger", ntohs(port)), 0);
    CU_ASSERT(time(NULL) - start < 10);
    CloseSocket(l);
}

static void testNUMBERS(void)
{
    int before, after, i, port;

    before = socket(st_any_family(), SOCK_DGRAM, 0);
    CloseSocket(before);
    for (i = 0; i < ROUNDS; i++) {
        port = free_port();
        CU_ASSERT_EQUAL(run("udp", port), 0);
        CU_ASSERT(bind_again(port));
    }
    after = socket(st_any_family(), SOCK_DGRAM, 0);
    CloseSocket(after);
    /* other programs open files too, but not one in every round */
    CU_ASSERT(after < before + ROUNDS / 2);
}

int main(int argc, char **argv)
{
    CU_pSuite p;
    int ok;

    progname = argv[0];
    if (argc > 3 && strcmp(argv[1], "--leave") == 0)
        return leave(argv[2], atoi(argv[3]));
    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library 4 not available - skipping TASKEND tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-taskend", ST_ANY)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("TaskEnd_Suite", init_suite, clean_suite);
    ok = p != NULL && CU_add_test(p, "UDP", testUDP) != NULL
        && CU_add_test(p, "PEER", testPEER) != NULL
        && CU_add_test(p, "LINGER", testLINGER) != NULL
        && CU_add_test(p, "NUMBERS", testNUMBERS) != NULL;
    if (ok) {
        CU_basic_set_mode(CU_BRM_VERBOSE);
        CU_basic_run_tests();
        ok = CU_get_number_of_failures() == 0;
    }
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return ok ? 0 : 20;
}
