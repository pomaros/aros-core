/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    ReadinessTest: poll(), select(), pselect() and eventfd() over the common
    fd.library wait, on a running AROS. Sockets over loopback, pipes (data,
    EOF and hangup), the event counter, owners mixed in one call, timeout
    accuracy, cross-task wake latency, close during a wait, zero entries,
    a break during a wait, select and poll agreeing, the pipe semantics
    the Rust crates rely on (pipe2(), O_NONBLOCK both ways, POLLRDNORM,
    events 0), two pipe read ends in one poll(), and pidfd_open().
    Descriptor references across posix_spawn(): many spawns that inherit a
    pipe leave no number behind, and dup2() onto an inherited number in the
    child leaves the parent's number alone. The end of a program that leaves
    event counters and bsdsocket native sockets open closes them, also when
    one of its threads is still inside a call on one. A console (CON:) waited on by
    two tasks at once, and WaitForChar() beside a poll(), with a line typed
    through input.device.

    Each case prints "[RDY] PASS name" or "[RDY] FAIL name: why"; a case that
    cannot run on this system prints "[RDY] SKIP name: why". The last line is
    "[RDY] result=PASS|FAIL pass=N fail=N skip=N".
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/fd.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <intuition/intuition.h>
#include <libraries/fd.h>

/* Descriptor numbers are system-wide on AROS: they may pass 64. */
#define FD_SETSIZE 1024

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <spawn.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include <proto/socket.h>
#include <bsdsocket/native.h>
#include <aros/libcall.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* <proto/socket.h> in a pthread program maps select() to WaitSelect()
   (defines/pthreadsocket.h); this test is about posixc's select(). */
#undef select

struct Library *SocketBase;
static char *self;

static int passed, failed, skipped;

/* Whether errno set inside posixc reaches this program. On hosted Darwin
   every program links its own static stdc, so it may not; then only
   return values are checked and errno is reported, not judged. */
static int errno_trusted;
#define ERRNO_IS(e) (!errno_trusted || errno == (e))

#define PASS(name) do { printf("[RDY] PASS %s\n", name); passed++; } while (0)
#define FAIL(name, ...) do { printf("[RDY] FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); failed++; } while (0)
#define SKIP(name, ...) do { printf("[RDY] SKIP %s: ", name); printf(__VA_ARGS__); printf("\n"); skipped++; } while (0)

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static int poll1(int fd, short events, int timeout, short *revents)
{
    struct pollfd p = { fd, events, 0 };
    int r = poll(&p, 1, timeout);
    *revents = p.revents;
    return r;
}

/* select's view of one descriptor: bit 1 read, 2 write, 4 except */
static int select1(int fd, int want, struct timeval *tv)
{
    fd_set r, w, x;
    int got = 0, n;
    if (fd < 0 || fd >= FD_SETSIZE)
    {
        printf("[RDY] descriptor %d is beyond FD_SETSIZE %d\n", fd, FD_SETSIZE);
        return -2;
    }
    FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&x);
    if (want & 1) FD_SET(fd, &r);
    if (want & 2) FD_SET(fd, &w);
    if (want & 4) FD_SET(fd, &x);
    n = select(fd + 1, &r, &w, &x, tv);
    if (n < 0) return -1;
    if (FD_ISSET(fd, &r)) got |= 1;
    if (FD_ISSET(fd, &w)) got |= 2;
    if (FD_ISSET(fd, &x)) got |= 4;
    return got;
}

static void case_eventfd(void)
{
    const char *name = "eventfd";
    struct timeval zero = { 0, 0 };
    uint64_t v = 0;
    short re;
    int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    if (fd < 0) { FAIL(name, "eventfd errno %d", errno); return; }
    printf("[RDY] eventfd descriptor %d\n", fd);
    if (poll1(fd, POLLIN | POLLOUT, 0, &re) != 1 || re != POLLOUT)
        { FAIL(name, "empty counter revents %#x", re); goto out; }
    if (select1(fd, 3, &zero) != 2) { FAIL(name, "select disagrees on empty counter"); goto out; }
    if (read(fd, &v, 8) != -1 || !ERRNO_IS(EAGAIN)) { FAIL(name, "empty read did not EAGAIN"); goto out; }
    v = 41;
    if (write(fd, &v, 8) != 8) { FAIL(name, "write errno %d", errno); goto out; }
    v = 1;
    write(fd, &v, 8);
    if (poll1(fd, POLLIN, 0, &re) != 1 || re != POLLIN) { FAIL(name, "set counter revents %#x", re); goto out; }
    zero.tv_sec = 0; zero.tv_usec = 0;
    if (select1(fd, 1, &zero) != 1) { FAIL(name, "select disagrees on set counter"); goto out; }
    if (read(fd, &v, 8) != 8 || v != 42) { FAIL(name, "read %llu", (unsigned long long)v); goto out; }
    if ((fcntl(fd, F_GETFD) & FD_CLOEXEC) == 0) { FAIL(name, "EFD_CLOEXEC lost"); goto out; }
    if ((fcntl(fd, F_GETFL) & O_NONBLOCK) == 0) { FAIL(name, "EFD_NONBLOCK lost"); goto out; }
    close(fd);
    fd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    if (read(fd, &v, 8) != 8 || v != 1 || read(fd, &v, 8) != 8 || v != 1 ||
        read(fd, &v, 8) != -1 || !ERRNO_IS(EAGAIN))
        { FAIL(name, "semaphore mode"); goto out; }
    if (eventfd(0, 0x40000000) != -1 || !ERRNO_IS(EINVAL)) { FAIL(name, "bad flags accepted"); goto out; }
    PASS(name);
out:
    close(fd);
}

static void case_pipe(void)
{
    const char *name = "pipe";
    int p[2];
    short re;
    char c;
    struct timeval zero = { 0, 0 };
    struct pollfd both[2];

    if (pipe(p) != 0) { FAIL(name, "pipe errno %d", errno); return; }
    if (poll1(p[0], POLLIN, 0, &re) != 0 || re != 0) { FAIL(name, "empty read end revents %#x", re); goto out; }
    if (poll1(p[1], POLLOUT, 0, &re) != 1 || re != POLLOUT) { FAIL(name, "write end revents %#x", re); goto out; }
    if (select1(p[0], 1, &zero) != 0) { FAIL(name, "select: empty read end readable"); goto out; }
    write(p[1], "x", 1);
    if (poll1(p[0], POLLIN, 100, &re) != 1 || re != POLLIN) { FAIL(name, "data revents %#x", re); goto out; }
    zero.tv_sec = 0; zero.tv_usec = 0;
    if (select1(p[0], 1, &zero) != 1) { FAIL(name, "select: data not readable"); goto out; }
    if (read(p[0], &c, 1) != 1 || c != 'x') { FAIL(name, "read"); goto out; }
    both[0].fd = p[0]; both[0].events = POLLIN;
    both[1].fd = p[1]; both[1].events = POLLOUT;
    if (poll(both, 2, 0) != 1 || both[0].revents || both[1].revents != POLLOUT)
        { FAIL(name, "two ends %#x %#x", both[0].revents, both[1].revents); goto out; }
    close(p[1]);
    p[1] = -1;
    if (poll1(p[0], POLLIN, 1000, &re) != 1 || !(re & POLLHUP))
        { FAIL(name, "hangup revents %#x", re); goto out; }
    zero.tv_sec = 0; zero.tv_usec = 0;
    if (select1(p[0], 1, &zero) != 1) { FAIL(name, "select: EOF not readable"); goto out; }
    if (read(p[0], &c, 1) != 0) { FAIL(name, "EOF read"); goto out; }
    PASS(name);
out:
    close(p[0]);
    if (p[1] >= 0) close(p[1]);
}

static void case_file(void)
{
    const char *name = "regular-file";
    short re;
    int fd = open("T:readiness.tmp", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { SKIP(name, "no T: (%d)", errno); return; }
    if (poll1(fd, POLLIN | POLLOUT, -1, &re) != 1 || re != (POLLIN | POLLOUT))
        FAIL(name, "revents %#x", re);
    else
        PASS(name);
    close(fd);
    unlink("T:readiness.tmp");
}

struct later { int fd; int delay_us; double written; int close_it; };
static void *later_thread(void *arg)
{
    struct later *l = arg;
    uint64_t one = 1;
    usleep(l->delay_us);
    l->written = now_us();
    if (l->close_it) close(l->fd);
    else write(l->fd, &one, 8);
    return NULL;
}

static void case_wake_latency(void)
{
    const char *name = "wake-latency";
    int fd = eventfd(0, 0), i, n = 30;
    double sum = 0, worst = 0;
    struct later l = { fd, 0, 0, 0 };
    pthread_t t;
    short re;
    uint64_t v;

    for (i = 0; i < n; i++) {
        double woke;
        l.delay_us = 10000 + (i % 5) * 3000;
        pthread_create(&t, NULL, later_thread, &l);
        if (poll1(fd, POLLIN, 5000, &re) != 1) { FAIL(name, "no wake at %d", i); pthread_join(t, NULL); goto out; }
        woke = now_us();
        pthread_join(t, NULL);
        read(fd, &v, 8);
        sum += woke - l.written;
        if (woke - l.written > worst) worst = woke - l.written;
    }
    printf("[RDY] wake-latency eventfd: mean %ld ns, worst %ld ns over %d writes from another task\n",
           (long)(sum * 1000 / n), (long)(worst * 1000), n);
    if (worst > 5000) FAIL(name, "worst wake %ld us", (long)worst);
    else PASS(name);
out:
    close(fd);
}


/* Cross-task wake cost averaged over many round trips: the clock may be
   too coarse to time one wake. Each round trip is two wakes through
   poll() on eventfd counters. */
struct pong { int ping, pong, rounds; };
static void *pong_thread(void *arg)
{
    struct pong *pp = arg;
    uint64_t v;
    short re;
    int i;
    for (i = 0; i < pp->rounds; i++) {
        if (poll1(pp->ping, POLLIN, 5000, &re) != 1) break;
        read(pp->ping, &v, 8);
        v = 1;
        write(pp->pong, &v, 8);
    }
    return NULL;
}

static void case_pingpong(void)
{
    const char *name = "wake-round-trips";
    struct pong pp = { eventfd(0, 0), eventfd(0, 0), 2000 };
    pthread_t t;
    uint64_t v;
    short re;
    int i;
    double t0, el;

    pthread_create(&t, NULL, pong_thread, &pp);
    t0 = now_us();
    for (i = 0; i < pp.rounds; i++) {
        v = 1;
        write(pp.ping, &v, 8);
        if (poll1(pp.pong, POLLIN, 5000, &re) != 1) break;
        read(pp.pong, &v, 8);
    }
    el = now_us() - t0;
    pthread_join(t, NULL);
    printf("[RDY] wake round trips: %d in %ld us, %ld ns per wake (write, poll wakes, read)\n",
           i, (long)el, (long)(el * 1000 / (2 * (i ? i : 1))));
    if (i != pp.rounds) FAIL(name, "stopped after %d", i);
    else PASS(name);
    close(pp.ping);
    close(pp.pong);
}

static void case_pipe_latency(void)
{
    const char *name = "pipe-wake-latency";
    int p[2], i, n = 20;
    double sum = 0, worst = 0;
    pthread_t t;
    short re;
    char c;

    if (pipe(p) != 0) { FAIL(name, "pipe"); return; }
    for (i = 0; i < n; i++) {
        double woke;
        struct later l = { p[1], 10000, 0, 0 };
        pthread_create(&t, NULL, later_thread, &l);
        if (poll1(p[0], POLLIN, 5000, &re) != 1) { FAIL(name, "no wake"); pthread_join(t, NULL); goto out; }
        woke = now_us();
        pthread_join(t, NULL);
        while (read(p[0], &c, 1) == 1 && poll1(p[0], POLLIN, 0, &re) == 1) {}
        sum += woke - l.written;
        if (woke - l.written > worst) worst = woke - l.written;
    }
    printf("[RDY] wake-latency pipe: mean %ld ns, worst %ld ns over %d writes from another task\n",
           (long)(sum * 1000 / n), (long)(worst * 1000), n);
    if (worst > 5000) FAIL(name, "worst wake %ld us", (long)worst);
    else PASS(name);
out:
    close(p[0]);
    close(p[1]);
}

static void case_timeouts(void)
{
    const char *name = "timeout";
    int p[2];
    double t0, el, el0, sel;
    short re;
    struct timeval tv = { 0, 150000 };
    struct timespec ts = { 0, 80000000 };
    sigset_t none;

    if (pipe(p) != 0) { FAIL(name, "pipe"); return; }
    t0 = now_us();
    if (poll1(p[0], POLLIN, 200, &re) != 0) { FAIL(name, "idle pipe ready"); goto out; }
    el = (now_us() - t0) / 1000;
    t0 = now_us();
    if (poll(NULL, 0, 100) != 0) { FAIL(name, "empty poll"); goto out; }
    el0 = (now_us() - t0) / 1000;
    t0 = now_us();
    if (select1(p[0], 1, &tv) != 0) { FAIL(name, "select idle"); goto out; }
    sel = (now_us() - t0) / 1000;
    sigemptyset(&none);
    t0 = now_us();
    if (pselect(0, NULL, NULL, NULL, &ts, &none) != 0) { FAIL(name, "pselect empty"); goto out; }
    printf("[RDY] timeout: poll 200 ms -> %ld us, poll(NULL,0,100) -> %ld us, select 150 ms -> %ld us,"
           " pselect 80 ms -> %ld us\n", (long)(el * 1000), (long)(el0 * 1000), (long)(sel * 1000),
           (long)(now_us() - t0));
    if (el < 199 || el > 260 || el0 < 99 || el0 > 160 || sel < 149 || sel > 210)
        FAIL(name, "deadline outside [-1 ms, +60 ms]");
    else
        PASS(name);
out:
    close(p[0]);
    close(p[1]);
}

static void case_close_during_wait(void)
{
    const char *name = "close-during-wait";
    int fd = eventfd(0, 0);
    struct later l = { fd, 30000, 0, 1 };
    pthread_t t;
    short re;
    double t0 = now_us();
    int r;

    pthread_create(&t, NULL, later_thread, &l);
    r = poll1(fd, POLLIN, 300, &re);
    pthread_join(t, NULL);
    /* the wait keeps the object it admitted and ends at its deadline */
    if (r != 0 || (now_us() - t0) < 299000)
        FAIL(name, "r=%d revents %#x after %ld us", r, re, (long)(now_us() - t0));
    else if (poll1(fd, POLLIN, 0, &re) != 1 || re != POLLNVAL)
        FAIL(name, "closed number revents %#x", re);
    else
        PASS(name);
}

static void case_mixed(int published)
{
    const char *name = "mixed-owners";
    int ev = eventfd(0, 0), p[2], sock = -1;
    struct pollfd f[4];
    struct later l;
    pthread_t t;
    int n, count = 3;

    /* A socket that stays idle: the loopback pair of case_sockets() ends at
       EOF, which is readable. */
    if (published >= 0)
    {
        struct sockaddr_in a;

        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sock = socket(AF_INET, SOCK_DGRAM, 0);
        if (sock >= 0 && bind(sock, (struct sockaddr *)&a, sizeof(a)))
        {
            CloseSocket(sock);
            sock = -1;
        }
    }
    if (pipe(p) != 0) { FAIL(name, "pipe"); close(ev); if (sock >= 0) CloseSocket(sock); return; }
    f[0].fd = p[0]; f[0].events = POLLIN;
    f[1].fd = ev; f[1].events = POLLIN;
    f[2].fd = -1; f[2].events = POLLIN;        /* skipped */
    if (sock >= 0) { f[3].fd = sock; f[3].events = POLLIN; count = 4; }
    l.fd = ev; l.delay_us = 20000; l.close_it = 0;
    pthread_create(&t, NULL, later_thread, &l);
    n = poll(f, count, 3000);
    pthread_join(t, NULL);
    if (n != 1 || f[0].revents || f[1].revents != POLLIN || f[2].revents ||
        (count == 4 && f[3].revents))
        FAIL(name, "n=%d revents %#x %#x %#x %#x", n, f[0].revents, f[1].revents, f[2].revents,
             count == 4 ? f[3].revents : 0);
    else
        PASS(name);
    if (sock < 0) printf("[RDY] mixed-owners ran without a socket entry\n");
    else CloseSocket(sock);
    close(ev);
    close(p[0]);
    close(p[1]);
}

static volatile sig_atomic_t interrupted;
static void on_sigint(int sig) { (void)sig; interrupted = 1; }
struct breaker { struct Task *task; };
static void *break_thread(void *arg)
{
    struct breaker *b = arg;
    usleep(30000);
    Signal(b->task, SIGBREAKF_CTRL_C);
    return NULL;
}

static void case_break(void)
{
    const char *name = "break-eintr";
    struct breaker b = { FindTask(NULL) };
    int p[2], r, e;
    short re;
    pthread_t t;
    void (*old)(int);

    if (pipe(p) != 0) { FAIL(name, "pipe"); return; }
    old = signal(SIGINT, on_sigint);
    SetSignal(0, SIGBREAKF_CTRL_C);
    pthread_create(&t, NULL, break_thread, &b);
    r = poll1(p[0], POLLIN, 3000, &re);
    e = errno;
    pthread_join(t, NULL);
    signal(SIGINT, old);
    if (r != -1 || (errno_trusted && e != EINTR) || !interrupted)
        FAIL(name, "r=%d errno=%d handler=%d", r, e, (int)interrupted);
    else
        PASS(name);
    close(p[0]);
    close(p[1]);
}

static void case_select_agrees(void)
{
    const char *name = "select-poll-agree";
    int ev = eventfd(1, EFD_NONBLOCK), p[2], fds[4], i, bad = 0;
    struct pollfd f[4];
    struct timeval zero = { 0, 0 };
    fd_set r, w;
    int maxfd = 0, n;

    if (pipe(p) != 0) { FAIL(name, "pipe"); close(ev); return; }
    write(p[1], "y", 1);
    fds[0] = ev; fds[1] = p[0]; fds[2] = p[1]; fds[3] = eventfd(0, 0);
    FD_ZERO(&r); FD_ZERO(&w);
    for (i = 0; i < 4; i++) {
        f[i].fd = fds[i]; f[i].events = POLLIN | POLLOUT;
        FD_SET(fds[i], &r); FD_SET(fds[i], &w);
        if (fds[i] > maxfd) maxfd = fds[i];
    }
    n = select(maxfd + 1, &r, &w, NULL, &zero);
    poll(f, 4, 0);
    for (i = 0; i < 4; i++) {
        int pr = (f[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
        int pw = (f[i].revents & (POLLOUT | POLLERR)) != 0;
        if (pr != (FD_ISSET(fds[i], &r) != 0) || pw != (FD_ISSET(fds[i], &w) != 0)) bad++;
    }
    /* select on a closed number is EBADF. The numbers are system-wide and the
       lowest free one is given out: the highest free one stays free. */
    {
        fd_set c;
        int closed = FD_SETSIZE - 1;

        while (closed > maxfd && FD_GetOwner(closed) != FD_OWNER_NONE) closed--;
        FD_ZERO(&c);
        FD_SET(closed, &c);
        zero.tv_sec = 0; zero.tv_usec = 0;
        if (closed == maxfd || select(closed + 1, &c, NULL, NULL, &zero) != -1 || !ERRNO_IS(EBADF)) bad += 10;
    }
    if (bad || n <= 0) FAIL(name, "bad=%d n=%d", bad, n);
    else PASS(name);
    for (i = 0; i < 4; i++) close(fds[i]);
}


/* What polling, async-io and mio expect of pipes. */
static void case_pipe_crates(void)
{
    const char *name = "pipe-crate-semantics";
    int p[2], i, n;
    short re;
    char buf[512];
    struct pollfd f;

    if (pipe2(p, O_CLOEXEC | O_NONBLOCK) != 0) { FAIL(name, "pipe2"); return; }
    if ((fcntl(p[0], F_GETFD) & FD_CLOEXEC) == 0 || (fcntl(p[1], F_GETFD) & FD_CLOEXEC) == 0)
        { FAIL(name, "pipe2 O_CLOEXEC lost"); goto out; }
    if ((fcntl(p[0], F_GETFL) & O_NONBLOCK) == 0) { FAIL(name, "pipe2 O_NONBLOCK lost"); goto out; }
    if (read(p[0], buf, 1) != -1 || !ERRNO_IS(EAGAIN)) { FAIL(name, "empty non-blocking read"); goto out; }
    /* fill the pipe without blocking: a write that does not fit is -1 */
    for (i = 0, n = 0; i < 100000; i++) {
        ssize_t w = write(p[1], buf, sizeof(buf));
        if (w < 0) break;
        n += (int)w;
    }
    if (i == 100000 || !ERRNO_IS(EAGAIN)) { FAIL(name, "full non-blocking write did not stop"); goto out; }
    printf("[RDY] pipe buffer held %d bytes before EAGAIN\n", n);
    if (poll1(p[1], POLLOUT, 0, &re) != 0) { FAIL(name, "full write end revents %#x", re); goto out; }
    /* POLLRDNORM alone, as polling's self-pipe waker asks */
    if (poll1(p[0], POLLRDNORM, 0, &re) != 1 || re != POLLRDNORM) { FAIL(name, "RDNORM revents %#x", re); goto out; }
    if (poll1(p[1], POLLWRNORM | POLLWRBAND, 0, &re) != 0) { FAIL(name, "WRNORM on full pipe %#x", re); goto out; }
    /* clearing O_NONBLOCK per end */
    if (fcntl(p[0], F_SETFL, 0) != 0 || (fcntl(p[0], F_GETFL) & O_NONBLOCK)) { FAIL(name, "F_SETFL clear"); goto out; }
    if (fcntl(p[0], F_SETFL, O_NONBLOCK) != 0) { FAIL(name, "F_SETFL set"); goto out; }
    while (read(p[0], buf, sizeof(buf)) > 0) {}
    if (poll1(p[1], POLLWRNORM, 0, &re) != 1 || re != POLLWRNORM) { FAIL(name, "WRNORM after drain %#x", re); goto out; }
    /* events 0 still reports hangup and errors */
    close(p[0]); p[0] = -1;
    f.fd = p[1]; f.events = 0; f.revents = 0;
    if (poll(&f, 1, 0) != 1 || !(f.revents & (POLLERR | POLLHUP)) || (f.revents & POLLOUT))
        { FAIL(name, "write end after reader closed %#x", f.revents); goto out; }
    printf("[RDY] write end after the reader closed: revents %#x\n", f.revents);
    PASS(name);
out:
    if (p[0] >= 0) close(p[0]);
    close(p[1]);
}

/* std's output(): stdout and stderr of a child read in one poll() */
static void case_two_pipes(void)
{
    const char *name = "two-pipe-read-ends";
    int a[2], b[2], got_a = 0, got_b = 0, rounds = 0;
    struct later la, lb;
    pthread_t ta, tb;
    struct pollfd f[2];
    char c[8];

    if (pipe(a) || pipe(b)) { FAIL(name, "pipe"); return; }
    la.fd = a[1]; la.delay_us = 20000; la.close_it = 0;
    lb.fd = b[1]; lb.delay_us = 40000; lb.close_it = 0;
    pthread_create(&ta, NULL, later_thread, &la);
    pthread_create(&tb, NULL, later_thread, &lb);
    while ((!got_a || !got_b) && rounds++ < 10) {
        f[0].fd = a[0]; f[0].events = POLLIN;
        f[1].fd = b[0]; f[1].events = POLLIN;
        if (poll(f, 2, 2000) <= 0) break;
        if (f[0].revents & POLLIN) { read(a[0], c, 8); got_a++; }
        if (f[1].revents & POLLIN) { read(b[0], c, 8); got_b++; }
    }
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    if (got_a != 1 || got_b != 1) FAIL(name, "a=%d b=%d after %d polls", got_a, got_b, rounds);
    else PASS(name);
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);
}

/* pidfd_open() on a spawned child: readable at exit, status still there */
static void case_pidfd(void)
{
    const char *name = "pidfd";
    char *args[] = { self, "child-sleep", NULL };
    pid_t pid;
    int fd, status = 0, r;
    short re;
    double t0;

    if (posix_spawn(&pid, self, NULL, NULL, args, NULL) != 0) { SKIP(name, "posix_spawn of %s failed", self); return; }
    fd = pidfd_open(pid, 0);
    if (fd < 0) { FAIL(name, "pidfd_open"); waitpid(pid, &status, 0); return; }
    if (poll1(fd, POLLIN, 0, &re) != 0) { FAIL(name, "running child readable %#x", re); goto out; }
    /* the status flags are the descriptor's own: async runtimes set
       O_NONBLOCK on every descriptor they wait on */
    if (fcntl(fd, F_GETFL) & O_NONBLOCK) { FAIL(name, "non-blocking at open"); goto out; }
    if (fcntl(fd, F_SETFL, O_NONBLOCK) != 0 || !(fcntl(fd, F_GETFL) & O_NONBLOCK))
        { FAIL(name, "F_SETFL O_NONBLOCK"); goto out; }
    t0 = now_us();
    r = poll1(fd, POLLIN, 5000, &re);
    printf("[RDY] pidfd readable %ld us after the wait began (child sleeps 200 ms)\n", (long)(now_us() - t0));
    if (r != 1 || re != POLLIN) { FAIL(name, "exit revents %#x r=%d", re, r); goto out; }
    if (waitpid(pid, &status, WNOHANG) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 5)
        { FAIL(name, "status not kept, 0x%x", status); goto out; }
    if (poll1(fd, POLLIN, 0, &re) != 1 || re != (POLLIN | POLLHUP)) { FAIL(name, "reaped revents %#x", re); goto out; }
    if (pidfd_open(getpid() + 100000, 0) != -1) { FAIL(name, "pidfd_open of a stranger"); goto out; }
    PASS(name);
out:
    close(fd);
}

/* --- descriptor references across posix_spawn() --- */

struct Library *FDBase;

/* Many children inherit a pipe and exit; the parent closes it each time.
   Every reference a child took on the inherited numbers must go with it,
   or the numbers stay registered and each pipe() gets new ones. */
static void case_spawn_inherit(void)
{
    const char *name = "spawn-inherit-refs";
    char *args[] = { self, "child-exit", NULL };
    int used[2 * 40], i, n = 0, p[2], status, lo = 1 << 30, hi = -1, left = 0;
    pid_t pid;

    if (!FDBase) { SKIP(name, "no fd.library"); return; }
    for (i = 0; i < 40; i++) {
        if (pipe(p) != 0) { FAIL(name, "pipe %d", i); return; }
        used[n++] = p[0]; used[n++] = p[1];
        if (p[0] < lo) lo = p[0];
        if (p[1] > hi) hi = p[1];
        if (posix_spawn(&pid, self, NULL, NULL, args, NULL) != 0)
            { SKIP(name, "posix_spawn of %s failed", self); close(p[0]); close(p[1]); return; }
        waitpid(pid, &status, 0);
        close(p[0]);
        close(p[1]);
    }
    usleep(100000);
    /* each number once: the next pipe may reuse a closed one */
    for (i = 0; i < n; i++) {
        int j, seen = 0;
        for (j = 0; j < i; j++)
            if (used[j] == used[i]) seen = 1;
        if (!seen && FD_GetOwner(used[i]) == FD_OWNER_POSIXC)
            left++;
    }
    printf("[RDY] spawn-inherit: 40 spawns, pipe numbers %d..%d, %d still registered after close\n",
           lo, hi, left);
    if (left)
        FAIL(name, "%d closed numbers still registered", left);
    else if (hi - lo > 8)
        FAIL(name, "pipe numbers kept growing (%d..%d)", lo, hi);
    else
        PASS(name);
}

/* The child dup2()s onto a number it inherited, closes it, and does it
   again onto the number with its local slot empty. The parent's number must
   stay registered and working. */
static void case_spawn_dup2(void)
{
    const char *name = "spawn-dup2-inherited";
    char arg[16];
    char *args[] = { self, "child-dup2", arg, NULL };
    int p[2], status = 0;
    pid_t pid;
    char c = 0;

    if (!FDBase) { SKIP(name, "no fd.library"); return; }
    if (pipe(p) != 0) { FAIL(name, "pipe"); return; }
    snprintf(arg, sizeof(arg), "%d", p[1]);
    if (posix_spawn(&pid, self, NULL, NULL, args, NULL) != 0)
        { SKIP(name, "posix_spawn of %s failed", self); goto out; }
    waitpid(pid, &status, 0);
    usleep(100000);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        { FAIL(name, "child status 0x%x", status); goto out; }
    if (FD_GetOwner(p[1]) != FD_OWNER_POSIXC)
        { FAIL(name, "the parent's write end %d was unregistered by the child", p[1]); goto out; }
    if (write(p[1], "x", 1) != 1 || read(p[0], &c, 1) != 1 || c != 'x')
        { FAIL(name, "the parent's pipe no longer works"); goto out; }
    PASS(name);
out:
    close(p[0]);
    close(p[1]);
}

static int child_dup2(int n)
{
    if (dup2(1, n) != n) return 1;   /* onto the inherited descriptor */
    if (close(n) != 0) return 2;
    if (dup2(1, n) != n) return 3;   /* onto the number, slot now empty */
    if (close(n) != 0) return 4;
    return 0;
}

/* --- a console waited on by several tasks --- */

static int con_fd = -1;
static BPTR con_fh;
static struct Window *con_win;

static int console_open(void)
{
    struct InfoData *id;
    long h = 0;

    if (con_fd >= 0)
        return 0;
    con_fd = open("CON:40/40/360/80/ReadinessTest console/CLOSE", O_RDWR);
    if (con_fd < 0)
        return -1;
    if (__get_default_file(con_fd, &h) != 0 || !h)
        return -2;
    con_fh = (BPTR)h;
    if (write(con_fd, "ReadinessTest: typing into this window\n", 39) != 39)
        return -3;
    id = AllocVec(sizeof(*id), MEMF_PUBLIC | MEMF_CLEAR);
    if (!id)
        return -4;
    if (DoPkt(((struct FileHandle *)BADDR(con_fh))->fh_Type, ACTION_DISK_INFO,
              (SIPTR)MKBADDR(id), 0, 0, 0, 0))
        con_win = (struct Window *)BADDR(id->id_VolumeNode);
    FreeVec(id);
    return con_win && con_win != (struct Window *)-1 ? 0 : -5;
}

/* Type "a" and Return into the console window. */
static int type_line(void)
{
    static const UWORD keys[] = { 0x20, 0x44 };
    struct MsgPort *mp = CreateMsgPort();
    struct IOStdReq *io = mp ? (struct IOStdReq *)CreateIORequest(mp, sizeof(*io)) : NULL;
    struct InputEvent ie;
    int i, ok = 0;

    if (io && OpenDevice("input.device", 0, (struct IORequest *)io, 0) == 0) {
        ActivateWindow(con_win);
        Delay(10);
        for (i = 0; i < 4; i++) {
            memset(&ie, 0, sizeof(ie));
            ie.ie_Class = IECLASS_RAWKEY;
            ie.ie_Code = keys[i / 2] | ((i & 1) ? IECODE_UP_PREFIX : 0);
            io->io_Command = IND_WRITEEVENT;
            io->io_Data = &ie;
            io->io_Length = sizeof(ie);
            DoIO((struct IORequest *)io);
        }
        CloseDevice((struct IORequest *)io);
        ok = 1;
    }
    if (io) DeleteIORequest((struct IORequest *)io);
    if (mp) DeleteMsgPort(mp);
    return ok;
}

/* Read what was typed, so that the next case starts with nothing. */
static void console_drain(void)
{
    char buf[64];
    short re;

    while (poll1(con_fd, POLLIN, 0, &re) == 1 && (re & POLLIN))
        if (read(con_fd, buf, sizeof(buf)) <= 0)
            break;
}

struct con_waiter
{
    pthread_t thread;
    int r;
    short re;
    double t;   /* when the wait ended */
};

static void *con_poll_thread(void *arg)
{
    struct con_waiter *w = arg;

    w->r = poll1(con_fd, POLLIN, 4000, &w->re);
    w->t = now_us();
    return NULL;
}

/* Two tasks in poll() on one console: a line wakes both. */
static void case_console_two_tasks(void)
{
    const char *name = "console-two-tasks";
    struct con_waiter w[2];
    double t0;
    int i, r;
    short re;

    if ((r = console_open()) != 0) { SKIP(name, "no console window (step %d)", -r); return; }
    console_drain();
    if (poll1(con_fd, POLLIN, 0, &re) != 0 || re) { FAIL(name, "idle console readable %#x", re); return; }
    memset(w, 0, sizeof(w));
    for (i = 0; i < 2; i++)
        pthread_create(&w[i].thread, NULL, con_poll_thread, &w[i]);
    usleep(300000);
    t0 = now_us();
    if (!type_line()) { SKIP(name, "no input.device"); }
    for (i = 0; i < 2; i++)
        pthread_join(w[i].thread, NULL);
    if (w[0].r == 0 && w[1].r == 0) {
        if (poll1(con_fd, POLLIN, 0, &re) == 1)
            FAIL(name, "input arrived but neither wait woke");
        else
            SKIP(name, "the typed line did not reach the console");
        return;
    }
    printf("[RDY] console-two-tasks: woke after %ld us and %ld us\n",
           (long)(w[0].t - t0), (long)(w[1].t - t0));
    if (w[0].r != 1 || w[1].r != 1 || !(w[0].re & POLLIN) || !(w[1].re & POLLIN))
        FAIL(name, "r=%d/%d revents %#x/%#x", w[0].r, w[1].r, w[0].re, w[1].re);
    else if (w[0].t - t0 > 1000000 || w[1].t - t0 > 1000000)
        FAIL(name, "a wait slept on with the line there");
    else
        PASS(name);
    console_drain();
}

/* WaitForChar() on the same console, through the same handle and through
   a second one, while another task sits in poll(): both answer, neither
   refuses or stops the other. */
static void case_console_waitforchar(void)
{
    const char *name = "console-waitforchar-beside-poll";
    struct con_waiter w;
    BPTR lock, fh2 = BNULL;
    double t0;
    LONG got, got2;
    int r;

    if ((r = console_open()) != 0) { SKIP(name, "no console window (step %d)", -r); return; }
    console_drain();
    memset(&w, 0, sizeof(w));
    pthread_create(&w.thread, NULL, con_poll_thread, &w);
    usleep(300000);
    t0 = now_us();
    SetIoErr(0);
    got = WaitForChar(con_fh, 100000);
    if (got || IoErr()) {
        FAIL(name, "idle WaitForChar beside a poll: %ld, IoErr %ld", (long)got, (long)IoErr());
        type_line();
        pthread_join(w.thread, NULL);
        return;
    }
    if (now_us() - t0 < 80000) {
        FAIL(name, "idle WaitForChar returned after %ld us", (long)(now_us() - t0));
        type_line();
        pthread_join(w.thread, NULL);
        return;
    }
    lock = DupLockFromFH(con_fh);
    if (lock && !(fh2 = OpenFromLock(lock)))
        UnLock(lock);
    if (fh2) {
        SetIoErr(0);
        got2 = WaitForChar(fh2, 100000);
        if (got2 || IoErr()) {
            FAIL(name, "second handle: %ld, IoErr %ld", (long)got2, (long)IoErr());
            Close(fh2);
            type_line();
            pthread_join(w.thread, NULL);
            return;
        }
    }
    type_line();
    t0 = now_us();
    got = WaitForChar(con_fh, 2000000);
    got2 = fh2 ? WaitForChar(fh2, 2000000) : 1;
    pthread_join(w.thread, NULL);
    if (fh2) Close(fh2);
    printf("[RDY] console-waitforchar: second handle %s, poll woke %ld us after the line\n",
           fh2 ? "tested" : "not available", (long)(w.t - t0));
    if (!got && !w.r) { SKIP(name, "the typed line did not reach the console"); return; }
    if (!got || !got2 || w.r != 1 || !(w.re & POLLIN))
        FAIL(name, "after the line: WaitForChar %ld/%ld, poll r=%d revents %#x", (long)got, (long)got2, w.r, w.re);
    else
        PASS(name);
    console_drain();
}

static int socket_pair(int *server, int *client, int *listener)
{
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    int l, c, s;

    *server = *client = *listener = -1;
    if (!(SocketBase = OpenLibrary("bsdsocket.library", 4)))
        return -1;
    if ((l = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -2;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) || listen(l, 2) ||
        getsockname(l, (struct sockaddr *)&a, &len)) { CloseSocket(l); return -3; }
    *listener = l;
    if ((c = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -4;
    *client = c;
    if (connect(c, (struct sockaddr *)&a, sizeof(a))) return -5;
    if ((s = accept(l, NULL, NULL)) < 0) return -6;
    *server = s;
    return 0;
}

/* --- what a program leaves open when it ends --- */

static LONG native_socket_call(struct aros_socket_request *r)
{
    r->version = AROS_SOCKET_ABI;
    return AROS_LC2(LONG, NativeSocket,
        AROS_LCA(struct aros_socket_request *, r, A0),
        AROS_LCA(ULONG, sizeof(*r), D0),
        struct Library *, SocketBase, AROS_SOCKET_VECTOR, BSDSocket);
}

static volatile int child_reading;
static void *child_reader(void *arg)
{
    char buf[4];
    struct aros_socket_request r = { .operation = AROS_SOCKET_RECV,
        .fd = *(int *)arg, .buffer = buf, .length = sizeof(buf) };
    child_reading = 1;
    native_socket_call(&r);
    return NULL;
}

/* The program that ends: an event counter, a connected native socket and its
   clone open, and with "blocked" a thread waiting for data on it. */
static int child_leave(const char *how, int port)
{
    struct sockaddr_in a;
    ULONG len = sizeof(a);
    struct aros_socket_request create = { .operation = AROS_SOCKET_CREATE,
        .arg0 = AF_INET, .arg1 = SOCK_STREAM };
    struct aros_socket_request connection = { .operation = AROS_SOCKET_CONNECT,
        .address = &a, .address_length = &len };
    struct aros_socket_request clone = { .operation = AROS_SOCKET_CLONE, .arg0 = 3 };
    static int fd;
    pthread_t t;

    if (!(SocketBase = OpenLibrary("bsdsocket.library", 4)) || eventfd(0, 0) < 0)
        return 1;
    if (native_socket_call(&create)) return 2;
    fd = clone.fd = connection.fd = create.result;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (native_socket_call(&connection)) return 3;
    if (native_socket_call(&clone)) return 4;
    if (!strcmp(how, "blocked")) {
        if (pthread_create(&t, NULL, child_reader, &fd)) return 5;
        while (!child_reading) usleep(1000);
        usleep(100000);
    }
    return 0;
}

static int registered(fd_owner_t owner)
{
    int i, n = 0;
    for (i = 0; i < 4096; i++)
        n += FD_GetOwner(i) == owner;
    return n;
}

static void case_program_end(const char *how)
{
    char name[32], port[16], buf[4];
    char *args[] = { self, "child-leave", (char *)how, port, NULL };
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    int l, s, status = 0, events, sockets, i, left = -1;
    short re = 0;
    pid_t pid;

    snprintf(name, sizeof(name), "program-end-%s", how);
    if (!FDBase) { SKIP(name, "no fd.library"); return; }
    if (!SocketBase) { SKIP(name, "no bsdsocket.library"); return; }
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if ((l = socket(AF_INET, SOCK_STREAM, 0)) < 0 || bind(l, (struct sockaddr *)&a, sizeof(a)) ||
        listen(l, 2) || getsockname(l, (struct sockaddr *)&a, &len))
        { SKIP(name, "no loopback listener"); if (l >= 0) CloseSocket(l); return; }
    snprintf(port, sizeof(port), "%d", ntohs(a.sin_port));
    events = registered(FD_OWNER_EVENT);
    sockets = registered(FD_OWNER_NATIVE_SOCKET);
    if (posix_spawn(&pid, self, NULL, NULL, args, NULL) != 0)
        { SKIP(name, "posix_spawn of %s failed", self); CloseSocket(l); return; }
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        { FAIL(name, "child status 0x%x", status); CloseSocket(l); return; }
    /* its last task may end a moment after its status is there */
    for (i = 0; i < 20 && left; i++) {
        usleep(50000);
        left = registered(FD_OWNER_EVENT) - events + registered(FD_OWNER_NATIVE_SOCKET) - sockets;
    }
    if (left)
        FAIL(name, "%d of its 3 descriptors are still registered", left);
    else if ((s = accept(l, NULL, NULL)) < 0)
        FAIL(name, "accept errno %d", errno);
    else {
        /* the number is gone; so must be the connection */
        if (poll1(s, POLLIN, 2000, &re) != 1 || recv(s, buf, sizeof(buf), 0) > 0)
            FAIL(name, "its peer sees no end of the connection, revents %#x", re);
        else
            PASS(name);
        CloseSocket(s);
    }
    CloseSocket(l);
}

static int case_sockets(void)
{
    const char *name = "sockets-loopback";
    int s, c, l, r;
    short re;
    struct pollfd f[2];
    char buf[8];
    struct timeval zero = { 0, 0 };

    r = socket_pair(&s, &c, &l);
    if (r == -1) { SKIP(name, "no bsdsocket.library"); return -1; }
    if (r < 0) { SKIP(name, "loopback setup step %d errno %d", -r, errno); goto out; }
    if (poll1(s, POLLIN, 0, &re) == 1 && re == POLLNVAL) {
        SKIP(name, "this bsdsocket.library does not publish its descriptors in fd.library");
        goto out;
    }
    f[0].fd = s; f[0].events = POLLIN | POLLOUT;
    f[1].fd = c; f[1].events = POLLIN;
    if (poll(f, 2, 0) != 1 || f[0].revents != POLLOUT || f[1].revents)
        { FAIL(name, "idle revents %#x %#x", f[0].revents, f[1].revents); goto out; }
    send(c, "ping", 4, 0);
    if (poll1(s, POLLIN, 1000, &re) != 1 || re != POLLIN) { FAIL(name, "data revents %#x", re); goto out; }
    if (select1(s, 1, &zero) != 1) { FAIL(name, "select disagrees on data"); goto out; }
    recv(s, buf, sizeof(buf), 0);
    shutdown(c, 2);
    if (poll1(s, POLLIN, 1000, &re) != 1 || !(re & POLLIN)) { FAIL(name, "EOF revents %#x", re); goto out; }
    PASS(name);
out:
    if (c >= 0) CloseSocket(c);
    if (l >= 0) CloseSocket(l);
    return s;
}

int main(int argc, char **argv)
{
    int sock;

    self = argv[0];
    if (argc > 1 && !strcmp(argv[1], "child-sleep")) {
        usleep(200000);
        return 5;
    }
    if (argc > 1 && !strcmp(argv[1], "child-exit"))
        return 0;
    if (argc > 2 && !strcmp(argv[1], "child-dup2"))
        return child_dup2(atoi(argv[2]));
    if (argc > 3 && !strcmp(argv[1], "child-leave"))
        return child_leave(argv[2], atoi(argv[3]));

    setvbuf(stdout, NULL, _IOLBF, 0);
    errno = 0;
    errno_trusted = close(-1) == -1 && errno == EBADF;
    printf("[RDY] errno of library calls: %s\n", errno_trusted ? "visible, checked" :
           "not visible here (static stdc), return values only");
    FDBase = OpenLibrary("fd.library", 54);
    printf("[RDY] ReadinessTest: fd.library %s\n", FDBase ? "54+" : "missing");
    case_eventfd();
    case_pipe();
    case_file();
    case_timeouts();
    case_wake_latency();
    case_pipe_latency();
    case_pingpong();
    case_close_during_wait();
    sock = case_sockets();
    case_mixed(sock);
    case_select_agrees();
    case_break();
    case_pipe_crates();
    case_two_pipes();
    case_pidfd();
    case_spawn_inherit();
    case_spawn_dup2();
    case_program_end("quiet");
    case_program_end("blocked");
    case_console_two_tasks();
    case_console_waitforchar();
    if (con_fd >= 0) close(con_fd);
    if (sock >= 0) CloseSocket(sock);
    if (SocketBase) CloseLibrary(SocketBase);
    printf("[RDY] result=%s pass=%d fail=%d skip=%d\n", failed ? "FAIL" : "PASS", passed, failed, skipped);
    return failed ? 10 : 0;
}
