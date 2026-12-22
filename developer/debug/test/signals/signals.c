/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    SignalTest: POSIX signals between processes on a running AROS. A child
    (this program again, started with posix_spawn() in a child mode) blocks
    in one call and is sent SIGTERM or SIGKILL: waitpid() must report
    WIFSIGNALED with that signal within 100 ms. The waits: read() and
    write() on a pipe, read() on a console and a socket, poll(), select(),
    waitpid(), sleep(), nanosleep(), usleep(), pthread_cond_wait(),
    pthread_cond_timedwait(), pthread_join(), sem_wait() and a contended
    pthread mutex, the main thread itself and the main thread parked in a
    join while workers run, and a wait of another library (an Exec Wait()
    that the wake ends, as it ends a bsdsocket call with EINTR) followed
    by the end of the program, and EINTR retry loops around recv() and
    around a call of another library made as bsdsocket makes it (the break
    set again and handed to the POSIX runtime). Then handlers (a SIGTERM handler that exits
    with its own code; EINTR from read(), poll() and nanosleep(); no EINTR
    with SA_RESTART; a handler run at the end of the program after a
    foreign wait, a blocked signal not; a handler run at the interruption
    of recv() and of such a call), masks (a child blocking SIGTERM
    survives it and dies of SIGKILL; sigpending()), raise() and
    kill(getpid()), SIGKILL that cannot be caught, SIGCHLD ignored by
    default, a break sent to the child's task (a Shell CTRL-C) that ends it
    as SIGINT, in a posixc wait and in those retry loops, a multi-threaded
    child that leaves no task behind and always reports the signal, a plain
    AmigaDOS command that gets the break, kill() on an exited child not yet
    reaped, a pidfd that becomes readable, and 200 spawn/kill rounds that
    leave descriptors and memory flat.

    Each case prints "[SIG] PASS name" or "[SIG] FAIL name: why"; a case
    that cannot run on this system prints "[SIG] SKIP name: why". The last
    line is "[SIG] result=PASS|FAIL pass=N fail=N skip=N".

    Two stress modes run alone, for races that a single pass rarely meets.
    "SignalTest rounds N" runs N spawn/kill rounds. "SignalTest orphans N"
    runs N times a killed child whose grandchild ends after it, as the last
    holder of the pipes on its descriptors 0 and 1, with spawn/kill rounds
    meanwhile. Each prints a "[SIG] ... done" line and returns 0 when every
    round went well, else 10. With the mungwall kernel argument, "orphans
    40" crashed or hung 6 boots in 10 while posix_spawn()'s launcher wrote
    into a freed handle at its exit.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/execbase.h>
#include <dos/dos.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <aros/crt_signals.h>

#include <proto/socket.h>
#include <sys/socket.h>
#include <netinet/in.h>

#undef select

#define DEADLINE_MS 100
#define THREAD_KILLS 300 /* one in a hundred went wrong */

struct Library *SocketBase;
static char *self;
static int passed, failed, skipped;

#define PASS(...) do { printf("[SIG] PASS "); printf(__VA_ARGS__); printf("\n"); passed++; } while (0)
#define FAIL(name, ...) do { printf("[SIG] FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); failed++; } while (0)
#define SKIP(name, ...) do { printf("[SIG] SKIP %s: ", name); printf(__VA_ARGS__); printf("\n"); skipped++; } while (0)

static double now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&ts, NULL);
}

/* ------------------------------------------------------------------ */
/* child side                                                          */
/* ------------------------------------------------------------------ */

/* The child reports it is about to block by writing one byte to stdout. */
static void ready(void)
{
    char c = 'R';

    write(1, &c, 1);
}

static volatile int handled;
static void on_signal(int sig)
{
    (void)sig;
    handled++;
}

/* A bound UDP socket nothing sends to, or -1. */
static int idle_socket(void)
{
    int s;
    struct sockaddr_in a;
    socklen_t len = sizeof(a);

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (!SocketBase)
        return -1;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)))
        return -1;
    getsockname(s, (struct sockaddr *)&a, &len);
    return s;
}

/* A call of another library as bsdsocket.library makes it: it sleeps
   until the break, sets the break again for its caller (tsleep()) and,
   before it returns EINTR, hands it to the POSIX runtime through the
   signal registry (api_posix_break()). */
static void foreign_call(void)
{
    struct CRTSignals *reg = CRTSignalsGet(FALSE);
    const struct CRTSignalProvider *p;
    APTR process = NULL;

    Wait(SIGBREAKF_CTRL_C);
    SetSignal(SIGBREAKF_CTRL_C, SIGBREAKF_CTRL_C);
    if (!reg)
        return;
    ObtainSemaphoreShared(&reg->cs_Sem);
    p = reg->cs_Provider;
    if (p && p->sp_Version >= 3)
        process = p->sp_Current();
    ReleaseSemaphore(&reg->cs_Sem);
    if (process)
        p->sp_Interrupted(process);
}

/* An exit function: the handler ran before it (43), or did not (44). */
static void exit_by_handled(void)
{
    _exit(handled == 1 ? 43 : 44);
}

static void install(int sig, int flags)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

static int block_forever_read(void)
{
    char c;

    return (int)read(0, &c, 1);
}

static void *worker_read(void *arg)
{
    (void)arg;
    block_forever_read();
    return NULL;
}

static void *worker_sleep(void *arg)
{
    (void)arg;
    for (;;)
        sleep_ms(1);
    return NULL;
}

static void *worker_lock(void *arg)
{
    pthread_mutex_t *m = arg;

    pthread_mutex_lock(m);
    block_forever_read();
    return NULL;
}

static void name_thread(pthread_t t, const char *what)
{
    char name[32];

    snprintf(name, sizeof(name), "sigt-%s-%ld", what, (long)getpid());
    pthread_setname_np(t, name);
}

static int child_main(const char *mode)
{
    if (!strcmp(mode, "read"))
    {
        ready();
        block_forever_read();
    }
    else if (!strcmp(mode, "write"))
    {
        int p[2];
        char buf[512];

        if (pipe(p))
            return 3;
        fcntl(p[1], F_SETFL, O_NONBLOCK);
        memset(buf, 'x', sizeof(buf));
        while (write(p[1], buf, sizeof(buf)) > 0)
            ;
        fcntl(p[1], F_SETFL, 0);
        ready();
        write(p[1], buf, 1);
    }
    else if (!strcmp(mode, "console"))
    {
        int fd = open("CON:0/0/320/80/SignalTest/AUTO", O_RDWR);
        char c;

        if (fd < 0)
            return 4;
        ready();
        read(fd, &c, 1);
    }
    else if (!strcmp(mode, "socket"))
    {
        int s = idle_socket();
        char c;

        if (s < 0)
            return 4;
        ready();
        recv(s, &c, 1, 0);
    }
    else if (!strcmp(mode, "socket-retry"))
    {
        /* The usual EINTR retry loop: only delivery at the interruption
           ends it. */
        int s = idle_socket();
        char c;

        if (s < 0)
            return 4;
        ready();
        while (recv(s, &c, 1, 0) < 0 && Errno() == EINTR)
            ;
    }
    else if (!strcmp(mode, "socket-eintr"))
    {
        int s = idle_socket();
        char c;

        if (s < 0)
            return 4;
        install(SIGUSR1, 0);
        ready();
        for (;;)
        {
            if (recv(s, &c, 1, 0) >= 0)
                return 10;
            if (Errno() != EINTR)
                return 11;
            /* the handler ran before recv() returned */
            if (handled == 1)
                return 0;
        }
    }
    else if (!strcmp(mode, "foreign-retry"))
    {
        /* bsdsocket's own: the call ends on the break, sets it again and
           hands it to the POSIX runtime; the caller retries on EINTR. */
        ready();
        for (;;)
            foreign_call();
    }
    else if (!strcmp(mode, "foreign-eintr"))
    {
        install(SIGUSR1, 0);
        ready();
        for (;;)
        {
            foreign_call();
            if (handled == 1)
                return 0;
        }
    }
    else if (!strcmp(mode, "foreign") || !strcmp(mode, "foreign-exit"))
    {
        /* A wait of another library: the wake ends it the way it ends a
           bsdsocket call with EINTR, and no POSIX delivery point follows
           before the program ends. */
        ready();
        Wait(SIGBREAKF_CTRL_C);
        if (!strcmp(mode, "foreign-exit"))
            exit(0);
    }
    else if (!strcmp(mode, "foreign-handler"))
    {
        install(SIGTERM, 0);
        atexit(exit_by_handled);
        ready();
        Wait(SIGBREAKF_CTRL_C);
        return 0; /* exit_by_handled() decides the status */
    }
    else if (!strcmp(mode, "foreign-masked"))
    {
        sigset_t s;

        sigemptyset(&s);
        sigaddset(&s, SIGTERM);
        sigprocmask(SIG_BLOCK, &s, NULL);
        ready();
        Wait(SIGBREAKF_CTRL_C);
        return 5;
    }
    else if (!strcmp(mode, "poll"))
    {
        struct pollfd p = { 0, POLLIN, 0 };

        ready();
        poll(&p, 1, -1);
    }
    else if (!strcmp(mode, "select"))
    {
        fd_set r;

        FD_ZERO(&r);
        FD_SET(0, &r);
        ready();
        select(1, &r, NULL, NULL, NULL);
    }
    else if (!strcmp(mode, "waitpid"))
    {
        pid_t g;
        char *argv[] = { self, "child", "sleep3", NULL };

        if (posix_spawn(&g, self, NULL, NULL, argv, NULL))
            return 3;
        ready();
        waitpid(g, NULL, 0);
    }
    else if (!strcmp(mode, "sleep3"))
        sleep(3);
    else if (!strcmp(mode, "sleep"))
    {
        ready();
        sleep(30);
    }
    else if (!strcmp(mode, "nanosleep"))
    {
        struct timespec ts = { 30, 0 };

        ready();
        nanosleep(&ts, NULL);
    }
    else if (!strcmp(mode, "usleep"))
    {
        ready();
        usleep(999999);
        usleep(999999);
        usleep(999999);
    }
    else if (!strcmp(mode, "condwait") || !strcmp(mode, "condtimedwait"))
    {
        pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t c = PTHREAD_COND_INITIALIZER;

        pthread_mutex_lock(&m);
        ready();
        if (mode[4] == 't')
        {
            struct timespec ts;

            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 30;
            pthread_cond_timedwait(&c, &m, &ts);
        }
        else
            pthread_cond_wait(&c, &m);
    }
    else if (!strcmp(mode, "join"))
    {
        pthread_t t;

        pthread_create(&t, NULL, worker_read, NULL);
        ready();
        pthread_join(t, NULL);
    }
    else if (!strcmp(mode, "semwait"))
    {
        sem_t s;

        sem_init(&s, 0, 0);
        ready();
        sem_wait(&s);
    }
    else if (!strcmp(mode, "mutex"))
    {
        pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_t t;

        pthread_create(&t, NULL, worker_lock, &m);
        sleep_ms(50);
        ready();
        pthread_mutex_lock(&m);
    }
    else if (!strcmp(mode, "parked"))
    {
        pthread_t t1, t2;

        pthread_create(&t1, NULL, worker_sleep, NULL);
        pthread_create(&t2, NULL, worker_sleep, NULL);
        ready();
        pthread_join(t1, NULL);
    }
    else if (!strcmp(mode, "threads"))
    {
        pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t c = PTHREAD_COND_INITIALIZER;
        pthread_t t1, t2;

        pthread_create(&t1, NULL, worker_read, NULL);
        pthread_create(&t2, NULL, worker_sleep, NULL);
        name_thread(t1, "w1");
        name_thread(t2, "w2");
        sleep_ms(30);
        pthread_mutex_lock(&m);
        ready();
        pthread_cond_wait(&c, &m);
    }
    else if (!strcmp(mode, "handler"))
    {
        install(SIGTERM, 0);
        ready();
        block_forever_read();
        return handled ? 42 : 1;
    }
    else if (!strcmp(mode, "masked"))
    {
        sigset_t s;

        sigemptyset(&s);
        sigaddset(&s, SIGTERM);
        sigprocmask(SIG_BLOCK, &s, NULL);
        ready();
        block_forever_read();
    }
    else if (!strcmp(mode, "allmasked"))
    {
        sigset_t s;

        sigfillset(&s);
        sigprocmask(SIG_BLOCK, &s, NULL);
        ready();
        block_forever_read();
    }
    else if (!strcmp(mode, "eintr-read"))
    {
        int r;

        install(SIGUSR1, 0);
        ready();
        r = block_forever_read();
        return (r == -1 && errno == EINTR && handled == 1) ? 0 : 10 + (r < 0 ? 0 : 1);
    }
    else if (!strcmp(mode, "eintr-poll"))
    {
        struct pollfd p = { 0, POLLIN, 0 };
        int r;

        install(SIGUSR1, SA_RESTART); /* poll() is never restarted */
        ready();
        r = poll(&p, 1, -1);
        return (r == -1 && errno == EINTR && handled == 1) ? 0 : 10;
    }
    else if (!strcmp(mode, "eintr-nanosleep"))
    {
        struct timespec ts = { 30, 0 }, rem = { 0, 0 };
        int r;

        install(SIGUSR1, 0);
        ready();
        r = nanosleep(&ts, &rem);
        return (r == -1 && errno == EINTR && handled == 1 && rem.tv_sec > 20) ? 0 : 10;
    }
    else if (!strcmp(mode, "restart-read"))
    {
        char c = 0;
        int r;

        install(SIGUSR1, SA_RESTART);
        ready();
        r = (int)read(0, &c, 1);
        return (r == 1 && c == 'x' && handled == 1) ? 0 : 10 + (r < 0 ? 0 : 1);
    }
    else if (!strcmp(mode, "exit7"))
        return 7;
    else
        return 99;
    return 0; /* the signal should have ended the child before */
}

/* ------------------------------------------------------------------ */
/* parent side                                                         */
/* ------------------------------------------------------------------ */

struct child
{
    pid_t pid;
    int in;  /* write end: the child's stdin */
    int out; /* read end: the child's stdout */
};

static int spawn_mode(struct child *c, const char *mode)
{
    int in[2], out[2];
    posix_spawn_file_actions_t fa;
    char *argv[] = { self, "child", (char *)mode, NULL };
    int err;

    if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC))
        return errno;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    err = posix_spawn(&c->pid, self, &fa, NULL, argv, NULL);
    posix_spawn_file_actions_destroy(&fa);
    close(in[0]);
    close(out[1]);
    if (err)
    {
        close(in[1]);
        close(out[0]);
        return err;
    }
    c->in = in[1];
    c->out = out[0];
    return 0;
}

/* Wait for the child's ready byte, then a little for it to block. */
static int await_ready(struct child *c)
{
    struct pollfd p = { c->out, POLLIN, 0 };
    char b;

    if (poll(&p, 1, 5000) != 1 || read(c->out, &b, 1) != 1)
        return 0;
    sleep_ms(30);
    return 1;
}

/* waitpid() with a deadline: 1 and *status when reaped, else 0. */
static int reap_within(pid_t pid, int *status, double ms)
{
    double end = now_ms() + ms;

    do
    {
        pid_t r = waitpid(pid, status, WNOHANG);

        if (r == pid)
            return 1;
        if (r < 0)
            return 0;
        sleep_ms(1);
    } while (now_ms() < end);
    return 0;
}

static void finish(struct child *c)
{
    close(c->in);
    close(c->out);
}

/* A child that would not go: SIGKILL it, and reap it if that works. */
static void dispose(struct child *c)
{
    int status;

    kill(c->pid, SIGKILL);
    if (!reap_within(c->pid, &status, 2000))
        printf("[SIG] note: child %ld still running after SIGKILL\n", (long)c->pid);
    finish(c);
}

static void describe(int status, char *buf, size_t len)
{
    if (WIFSIGNALED(status))
        snprintf(buf, len, "signalled %d", WTERMSIG(status));
    else if (WIFEXITED(status))
        snprintf(buf, len, "exited %d", WEXITSTATUS(status));
    else
        snprintf(buf, len, "status 0x%x", status);
}

/* Child blocked in mode, sent sig: must die of sig within the deadline. */
static void case_killed(const char *mode, int sig)
{
    char name[64], how[32];
    struct child c;
    int status = 0, err;
    double t0, dt;

    snprintf(name, sizeof(name), "%s %s", mode, sig == SIGKILL ? "SIGKILL" : "SIGTERM");
    err = spawn_mode(&c, mode);
    if (err)
    {
        FAIL(name, "posix_spawn: %s", strerror(err));
        return;
    }
    if (!await_ready(&c))
    {
        int st;

        if (reap_within(c.pid, &st, 200))
        {
            describe(st, how, sizeof(how));
            if (!strcmp(mode, "console") || !strncmp(mode, "socket", 6))
                SKIP(name, "the child could not open its %s (%s)", mode, how);
            else
                FAIL(name, "the child ended before blocking (%s)", how);
            finish(&c);
        }
        else
        {
            FAIL(name, "no ready byte from the child");
            dispose(&c);
        }
        return;
    }
    t0 = now_ms();
    if (kill(c.pid, sig))
    {
        FAIL(name, "kill: %s", strerror(errno));
        dispose(&c);
        return;
    }
    if (!reap_within(c.pid, &status, DEADLINE_MS))
    {
        FAIL(name, "still running %d ms after the signal", DEADLINE_MS);
        dispose(&c);
        return;
    }
    dt = now_ms() - t0;
    describe(status, how, sizeof(how));
    if (WIFSIGNALED(status) && WTERMSIG(status) == sig)
        PASS("%s (%d us)", name, (int)(dt * 1000));
    else
        FAIL(name, "%s", how);
    finish(&c);
}

/* Child in mode, sent sig: must exit with code within ms. */
static void case_exit(const char *name, const char *mode, int sig, int code,
                      const char *feed, int ms)
{
    struct child c;
    int status = 0, err;
    char how[32];

    err = spawn_mode(&c, mode);
    if (err)
    {
        FAIL(name, "posix_spawn: %s", strerror(err));
        return;
    }
    if (!await_ready(&c))
    {
        FAIL(name, "no ready byte from the child");
        dispose(&c);
        return;
    }
    kill(c.pid, sig);
    if (feed)
    {
        sleep_ms(50);
        write(c.in, feed, strlen(feed));
    }
    if (!reap_within(c.pid, &status, ms))
    {
        FAIL(name, "still running %d ms after the signal", ms);
        dispose(&c);
        return;
    }
    describe(status, how, sizeof(how));
    if (WIFEXITED(status) && WEXITSTATUS(status) == code)
        PASS("%s", name);
    else
        FAIL(name, "%s, expected exit %d", how, code);
    finish(&c);
}

static void case_masked(void)
{
    const char *name = "blocked SIGTERM survives, SIGKILL ends";
    struct child c;
    int status = 0;
    pid_t r;

    if (spawn_mode(&c, "masked") || !await_ready(&c))
    {
        FAIL(name, "child did not start");
        return;
    }
    kill(c.pid, SIGTERM);
    sleep_ms(200);
    r = waitpid(c.pid, &status, WNOHANG);
    if (r != 0)
    {
        FAIL(name, "child ended on a blocked SIGTERM (waitpid %ld)", (long)r);
        finish(&c);
        return;
    }
    kill(c.pid, SIGKILL);
    if (!reap_within(c.pid, &status, DEADLINE_MS))
    {
        FAIL(name, "SIGKILL did not end it");
        dispose(&c);
        return;
    }
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
        PASS("%s", name);
    else
        FAIL(name, "status 0x%x", status);
    finish(&c);
}

static void case_allmasked(void)
{
    const char *name = "SIGKILL cannot be blocked";
    struct child c;
    int status = 0;

    if (spawn_mode(&c, "allmasked") || !await_ready(&c))
    {
        FAIL(name, "child did not start");
        return;
    }
    kill(c.pid, SIGKILL);
    if (!reap_within(c.pid, &status, DEADLINE_MS))
    {
        FAIL(name, "child survived");
        dispose(&c);
        return;
    }
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
        PASS("%s", name);
    else
        FAIL(name, "status 0x%x", status);
    finish(&c);
}

static int task_named(const char *name)
{
    struct Task *t;

    Forbid();
    t = FindTask((STRPTR)name);
    Permit();
    return t != NULL;
}

static void case_threads(int sig)
{
    char name[64], w1[32], w2[32];
    struct child c;
    int status = 0, i;

    snprintf(name, sizeof(name), "threaded child %s leaves no task",
             sig == SIGKILL ? "SIGKILL" : "SIGTERM");
    if (spawn_mode(&c, "threads") || !await_ready(&c))
    {
        FAIL(name, "child did not start");
        return;
    }
    snprintf(w1, sizeof(w1), "sigt-w1-%ld", (long)c.pid);
    snprintf(w2, sizeof(w2), "sigt-w2-%ld", (long)c.pid);
    if (!task_named(w1) || !task_named(w2))
    {
        SKIP(name, "worker tasks not found by name before the kill");
        dispose(&c);
        return;
    }
    kill(c.pid, sig);
    if (!reap_within(c.pid, &status, DEADLINE_MS))
    {
        FAIL(name, "still running %d ms after the signal", DEADLINE_MS);
        dispose(&c);
        return;
    }
    for (i = 0; i < 20 && (task_named(w1) || task_named(w2)); i++)
        sleep_ms(10);
    if (task_named(w1) || task_named(w2))
        FAIL(name, "worker task left: %s%s%s", task_named(w1) ? w1 : "",
             task_named(w1) && task_named(w2) ? " " : "", task_named(w2) ? w2 : "");
    else if (!(WIFSIGNALED(status) && WTERMSIG(status) == sig))
        FAIL(name, "status 0x%x", status);
    else
        PASS("%s", name);
    finish(&c);
}

/* Whichever thread takes the signal, the program's own task, which it woke
   too, must not return from its wait and end the process by itself. */
static void case_threads_race(void)
{
    const char *name = "SIGKILL taken by any thread is the status";
    struct child c;
    int status, i, normal = 0, last = 0;

    for (i = 0; i < THREAD_KILLS; i++)
    {
        status = 0;
        if (spawn_mode(&c, "threads") || !await_ready(&c))
        {
            FAIL(name, "child %d did not start", i);
            return;
        }
        kill(c.pid, SIGKILL);
        if (!reap_within(c.pid, &status, DEADLINE_MS))
        {
            FAIL(name, "child %d still running %d ms after the signal", i, DEADLINE_MS);
            dispose(&c);
            return;
        }
        if (!(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL))
        {
            normal++;
            last = status;
        }
        finish(&c);
    }
    if (normal)
        FAIL(name, "%d of %d children ended otherwise, status 0x%x", normal, THREAD_KILLS, last);
    else
        PASS("%s, %d times", name, THREAD_KILLS);
}

/* A Shell CTRL-C: a break sent straight to the program's task. */
static void case_break(const char *name, const char *mode)
{
    struct child c;
    struct Task *t;
    int status = 0;

    if (spawn_mode(&c, mode) || !await_ready(&c))
    {
        FAIL(name, "child did not start");
        return;
    }
    Forbid();
    t = FindTaskByPID((ULONG)c.pid);
    if (t)
        Signal(t, SIGBREAKF_CTRL_C);
    Permit();
    if (!t)
    {
        FAIL(name, "no task for pid %ld", (long)c.pid);
        dispose(&c);
        return;
    }
    if (!reap_within(c.pid, &status, DEADLINE_MS))
    {
        FAIL(name, "still running %d ms after the break", DEADLINE_MS);
        dispose(&c);
        return;
    }
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGINT)
        PASS("%s", name);
    else
        FAIL(name, "status 0x%x", status);
    finish(&c);
}

static void case_amigados(void)
{
    const char *name = "AmigaDOS command gets the break";
    char *argv[] = { "C:Wait", "10", NULL };
    pid_t pid;
    int status = 0, err;
    double t0;

    if (access("C:Wait", F_OK))
    {
        SKIP(name, "no C:Wait");
        return;
    }
    err = posix_spawn(&pid, "C:Wait", NULL, NULL, argv, NULL);
    if (err)
    {
        FAIL(name, "posix_spawn: %s", strerror(err));
        return;
    }
    sleep_ms(200);
    t0 = now_ms();
    kill(pid, SIGTERM);
    if (!reap_within(pid, &status, 500))
    {
        FAIL(name, "C:Wait still running 500 ms after SIGTERM");
        kill(pid, SIGKILL);
        reap_within(pid, &status, 12000);
        return;
    }
    if (WIFEXITED(status))
        PASS("%s (exit %d after %d us)", name, WEXITSTATUS(status), (int)((now_ms() - t0) * 1000));
    else
        FAIL(name, "status 0x%x", status);
}

static void case_zombie(void)
{
    const char *name = "kill on an exited child not reaped";
    struct child c;
    int status = 0, r0, r1, e1 = 0;

    if (spawn_mode(&c, "exit7"))
    {
        FAIL(name, "posix_spawn");
        return;
    }
    sleep_ms(300);
    r0 = kill(c.pid, 0);
    r1 = kill(c.pid, SIGTERM);
    if (r1)
        e1 = errno;
    if (waitpid(c.pid, &status, 0) != c.pid)
        FAIL(name, "waitpid: %s", strerror(errno));
    else if (r0 != 0 || (r1 != 0 && e1 != ESRCH))
        FAIL(name, "kill(0) %d, kill(SIGTERM) %d errno %d", r0, r1, e1);
    else if (!WIFEXITED(status) || WEXITSTATUS(status) != 7)
        FAIL(name, "status 0x%x, expected exit 7", status);
    else
        PASS("%s (kill %s)", name, r1 ? "ESRCH" : "succeeded");
    finish(&c);
    if (kill(c.pid, 0) == 0 || errno != ESRCH)
        FAIL("kill on a reaped child", "returned %s", "no ESRCH");
    else
        PASS("kill on a reaped child gives ESRCH");
}

static void case_pidfd(void)
{
    const char *name = "pidfd readable after SIGTERM";
    struct child c;
    struct pollfd p;
    int fd, status = 0;

    if (spawn_mode(&c, "read") || !await_ready(&c))
    {
        FAIL(name, "child did not start");
        return;
    }
    fd = pidfd_open(c.pid, 0);
    if (fd < 0)
    {
        FAIL(name, "pidfd_open: %s", strerror(errno));
        dispose(&c);
        return;
    }
    kill(c.pid, SIGTERM);
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, DEADLINE_MS) != 1 || !(p.revents & POLLIN))
        FAIL(name, "not readable within %d ms", DEADLINE_MS);
    else if (waitpid(c.pid, &status, 0) != c.pid || !WIFSIGNALED(status) ||
             WTERMSIG(status) != SIGTERM)
        FAIL(name, "status 0x%x", status);
    else
        PASS("%s", name);
    close(fd);
    finish(&c);
}

/* In this process: handlers, masks and the self-directed paths. */
static void case_self(void)
{
    struct sigaction sa;
    sigset_t s, pend;

    install(SIGUSR1, 0);
    handled = 0;
    raise(SIGUSR1);
    if (handled == 1)
        PASS("raise() runs the handler before it returns");
    else
        FAIL("raise() runs the handler before it returns", "handled %d", handled);

    handled = 0;
    kill(getpid(), SIGUSR1);
    if (handled == 1)
        PASS("kill(getpid()) runs the handler before it returns");
    else
        FAIL("kill(getpid()) runs the handler before it returns", "handled %d", handled);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    if (sigaction(SIGKILL, &sa, NULL) == -1 && errno == EINVAL)
        PASS("SIGKILL cannot be caught");
    else
        FAIL("SIGKILL cannot be caught", "sigaction did not fail with EINVAL");

    install(SIGUSR2, 0);
    handled = 0;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigprocmask(SIG_BLOCK, &s, NULL);
    raise(SIGUSR2);
    sigemptyset(&pend);
    sigpending(&pend);
    if (handled == 0 && sigismember(&pend, SIGUSR2))
    {
        sigprocmask(SIG_UNBLOCK, &s, NULL);
        if (handled == 1)
            PASS("blocked signal pending, delivered on unblock");
        else
            FAIL("blocked signal pending, delivered on unblock", "not delivered on unblock");
    }
    else
    {
        int before = handled;

        sigprocmask(SIG_UNBLOCK, &s, NULL);
        FAIL("blocked signal pending, delivered on unblock",
             "handled %d while blocked, sigpending reports it: %d", before,
             sigismember(&pend, SIGUSR2));
    }

    signal(SIGCHLD, SIG_DFL);
    kill(getpid(), SIGCHLD);
    PASS("SIGCHLD is ignored by default");
    signal(SIGUSR1, SIG_DFL);
    signal(SIGUSR2, SIG_DFL);
}

static int count_fds(void)
{
    int fd, n = 0;

    for (fd = 0; fd < 256; fd++)
        if (fcntl(fd, F_GETFD) != -1)
            n++;
    return n;
}

static int one_round(void)
{
    struct child c;
    int status;

    if (spawn_mode(&c, "read") || !await_ready(&c))
        return 0;
    kill(c.pid, SIGTERM);
    if (!reap_within(c.pid, &status, 1000))
    {
        dispose(&c);
        return 0;
    }
    finish(&c);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM;
}

/* A child that started a grandchild and is killed: the grandchild keeps
   the pipes on its descriptors 0 and 1 and ends after it, as the last
   holder of those handles. While it runs, spawn/kill rounds keep DOS
   packets in flight. 1 if all went well. */
static int orphan_round(void)
{
    struct child c;
    int status, i, ok = 0;

    if (spawn_mode(&c, "waitpid") || !await_ready(&c))
        return 0;
    kill(c.pid, SIGKILL);
    if (!reap_within(c.pid, &status, 1000))
    {
        dispose(&c);
        return 0;
    }
    finish(&c);
    for (i = 0; i < 4; i++)
        ok += one_round();
    return ok == 4;
}

/* The descriptor table and the memory belong to the whole system: another
   program that opens or closes something meanwhile changes the counts too.
   A leak of ours comes back every time, so changed counts are measured
   again before they fail the case. */
static void case_rounds(void)
{
    const char *name = "200 spawn/kill rounds leave descriptors and memory flat";
    int i, tries, fds0, fds1, ok;
    IPTR mem0, mem1;

    for (i = 0; i < 10; i++)
        one_round();
    for (tries = 1; ; tries++)
    {
        sleep_ms(200);
        fds0 = count_fds();
        mem0 = AvailMem(MEMF_ANY);
        for (i = 0, ok = 0; i < 200; i++)
            ok += one_round();
        sleep_ms(500);
        fds1 = count_fds();
        mem1 = AvailMem(MEMF_ANY);
        printf("[SIG] note: rounds ok %d/200, descriptors %d -> %d, free memory %lu -> %lu\n",
               ok, fds0, fds1, (unsigned long)mem0, (unsigned long)mem1);
        if (ok != 200 || tries == 3 ||
            (fds1 == fds0 && mem1 + 256 * 1024 >= mem0))
            break;
    }
    if (ok != 200)
        FAIL(name, "%d rounds failed", 200 - ok);
    else if (fds1 != fds0)
        FAIL(name, "descriptors %d -> %d, changed %d times", fds0, fds1, tries);
    else if (mem1 + 256 * 1024 < mem0)
        FAIL(name, "free memory dropped by %lu bytes, %d times",
             (unsigned long)(mem0 - mem1), tries);
    else
        PASS("%s", name);
}

int main(int argc, char **argv)
{
    static const char *waits[] = {
        "read", "write", "console", "socket", "poll", "select", "waitpid",
        "sleep", "nanosleep", "usleep", "condwait", "condtimedwait", "join",
        "semwait", "mutex", "parked", "foreign", "foreign-exit",
        "foreign-retry", "socket-retry", NULL
    };
    int have_socket;
    int i;

    self = argv[0];
    if (argc >= 3 && !strcmp(argv[1], "child"))
        return child_main(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "rounds"))
    {
        int n = atoi(argv[2]), ok = 0;

        setvbuf(stdout, NULL, _IOLBF, 0);
        signal(SIGPIPE, SIG_IGN);
        for (i = 0; i < n; i++)
        {
            ok += one_round();
            if ((i + 1) % 100 == 0)
                printf("[SIG] rounds %d/%d ok %d\n", i + 1, n, ok);
        }
        printf("[SIG] rounds done %d/%d ok %d\n", n, n, ok);
        return ok == n ? 0 : 10;
    }
    if (argc >= 3 && !strcmp(argv[1], "orphans"))
    {
        int n = atoi(argv[2]), ok = 0, tail = 0;

        setvbuf(stdout, NULL, _IOLBF, 0);
        signal(SIGPIPE, SIG_IGN);
        for (i = 0; i < n; i++)
        {
            ok += orphan_round();
            if ((i + 1) % 25 == 0)
                printf("[SIG] orphans %d/%d ok %d\n", i + 1, n, ok);
        }
        /* rounds while the last grandchildren end */
        for (i = 0; i < 40; i++)
            tail += one_round();
        printf("[SIG] orphans done %d/%d ok %d, tail %d/40\n", n, n, ok, tail);
        return ok == n && tail == 40 ? 0 : 10;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    {
        struct Library *sb = OpenLibrary("bsdsocket.library", 4);

        have_socket = sb != NULL;
        if (sb)
            CloseLibrary(sb);
    }

    for (i = 0; waits[i]; i++)
    {
        if (!strncmp(waits[i], "socket", 6) && !have_socket)
        {
            char name[64];

            snprintf(name, sizeof(name), "%s SIGTERM", waits[i]);
            SKIP(name, "no bsdsocket.library (no TCP/IP stack running)");
            snprintf(name, sizeof(name), "%s SIGKILL", waits[i]);
            SKIP(name, "no bsdsocket.library (no TCP/IP stack running)");
            continue;
        }
        case_killed(waits[i], SIGTERM);
        case_killed(waits[i], SIGKILL);
    }

    case_exit("SIGTERM handler runs, child exits with its code", "handler", SIGTERM, 42, NULL, 500);
    case_exit("read EINTR after a handler", "eintr-read", SIGUSR1, 0, NULL, 500);
    case_exit("poll EINTR after a handler", "eintr-poll", SIGUSR1, 0, NULL, 500);
    case_exit("nanosleep EINTR after a handler", "eintr-nanosleep", SIGUSR1, 0, NULL, 500);
    case_exit("read restarted with SA_RESTART", "restart-read", SIGUSR1, 0, "x", 500);
    case_exit("SIGTERM handler runs at the end after a foreign wait", "foreign-handler",
              SIGTERM, 43, NULL, 500);
    case_exit("blocked SIGTERM not delivered at the end after a foreign wait",
              "foreign-masked", SIGTERM, 5, NULL, 500);
    case_exit("handler runs at the interruption of another library's call",
              "foreign-eintr", SIGUSR1, 0, NULL, 500);
    if (have_socket)
        case_exit("handler runs at the interruption of recv()", "socket-eintr",
                  SIGUSR1, 0, NULL, 500);
    else
        SKIP("handler runs at the interruption of recv()", "no bsdsocket.library");
    case_masked();
    case_allmasked();
    case_threads(SIGTERM);
    case_threads(SIGKILL);
    case_threads_race();
    case_break("a break no kill() sent is SIGINT", "read");
    case_break("a break during an EINTR retry loop of another library is SIGINT",
               "foreign-retry");
    if (have_socket)
        case_break("a break during a socket EINTR retry loop is SIGINT", "socket-retry");
    else
        SKIP("a break during a socket EINTR retry loop is SIGINT", "no bsdsocket.library");
    case_amigados();
    case_zombie();
    case_pidfd();
    case_self();
    case_rounds();

    printf("[SIG] result=%s pass=%d fail=%d skip=%d\n",
           failed ? "FAIL" : "PASS", passed, failed, skipped);
    return failed ? RETURN_ERROR : RETURN_OK;
}
