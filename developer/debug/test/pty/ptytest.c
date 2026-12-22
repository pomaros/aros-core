/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    PtyTest: pseudo-terminals (PTY:, posixc openpty()) on a running AROS.
    Children are this program again in a child mode, AmigaDOS commands and
    a Shell, started with the slave as their stdio, the way a terminal
    emulator starts them: openpty(), posix_spawn() with the slave on 0, 1
    and 2 and POSIX_SPAWN_SETSID.

    Each case prints "[PTY] PASS name" or "[PTY] FAIL name: why"; a case
    that cannot run on this system prints "[PTY] SKIP name: why". The last
    line is "[PTY] result=PASS|FAIL pass=N fail=N skip=N". Needs L:pty-handler
    and DEVS:DOSDrivers/PTY mounted.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <dos/cliinit.h>
#include <dos/tty.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MIB (1024 * 1024)

static char *self;
static int passed, failed, skipped;

#define PASS(...) do { printf("[PTY] PASS "); printf(__VA_ARGS__); printf("\n"); passed++; } while (0)
#define FAIL(name, ...) do { printf("[PTY] FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); failed++; } while (0)
#define SKIP(name, ...) do { printf("[PTY] SKIP %s: ", name); printf(__VA_ARGS__); printf("\n"); skipped++; } while (0)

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

/* --- The terminal side ---------------------------------------------------- */

/* What the master read so far, as text for the messages. */
static char out[16384];
static size_t outlen;
static int out_eof;

static void out_reset(void)
{
    outlen = 0;
    out_eof = 0;
    out[0] = 0;
}

static const char *find(const char *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle), i;

    for (i = 0; i + k <= n; i++)
        if (!memcmp(hay + i, needle, k))
            return hay + i;
    return NULL;
}

/* One read from the master, waiting at most ms: 1 data, 0 end of file,
   -1 nothing came. */
static int pump(int m, int ms)
{
    struct pollfd p = { m, POLLIN, 0 };
    char buf[1024];
    ssize_t n;

    if (out_eof || poll(&p, 1, ms) <= 0)
        return -1;
    if (!(p.revents & (POLLIN | POLLHUP | POLLERR)))
        return -1;
    n = read(m, buf, sizeof(buf));
    if (n <= 0)
    {
        out_eof = 1;
        return 0;
    }
    if (outlen + n >= sizeof(out))
    {
        /* keep the last half */
        memmove(out, out + outlen / 2, outlen - outlen / 2);
        outlen -= outlen / 2;
    }
    memcpy(out + outlen, buf, n);
    outlen += n;
    out[outlen] = 0;
    return 1;
}

/* Whether needle shows up on the terminal within ms. */
static int expect(int m, const char *needle, int ms)
{
    double end = now_ms() + ms;

    for (;;)
    {
        double left;

        if (find(out, outlen, needle))
            return 1;
        left = end - now_ms();
        if (left <= 0 || pump(m, (int)left + 1) == 0)
            return find(out, outlen, needle) != NULL;
    }
}

/* Whether the master reads end of file within ms. */
static int expect_eof(int m, int ms)
{
    double end = now_ms() + ms;

    while (!out_eof && now_ms() < end)
        pump(m, (int)(end - now_ms()) + 1);
    return out_eof;
}

static int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;

    while (n)
    {
        ssize_t k = write(fd, p, n);

        if (k <= 0)
            return -1;
        p += k;
        n -= k;
    }
    return 0;
}

static int type(int m, const char *s)
{
    return write_all(m, s, strlen(s));
}

/* The last output, printable, for a failure message. */
static const char *shown(void)
{
    static char buf[200];
    size_t from = outlen > 60 ? outlen - 60 : 0, i, k = 0;

    for (i = from; i < outlen && k < sizeof(buf) - 5; i++)
    {
        unsigned char c = out[i];

        if (c >= 32 && c < 127)
            buf[k++] = c;
        else
            k += sprintf(buf + k, "\\x%02x", c);
    }
    buf[k] = 0;
    return buf;
}

/* Starts argv[0] with a new pseudo-terminal's slave as 0, 1 and 2 and as
   its console: what a terminal emulator does. A bare name is looked up as
   posix_spawnp() does. */
static int spawn_on(int *master, pid_t *pid, char *const argv[],
                    const struct winsize *ws, int disc)
{
    int search = !strchr(argv[0], '/') && !strchr(argv[0], ':');
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    int m, s, err;

    if (openpty(&m, &s, NULL, NULL, ws))
        return errno;
    if (disc >= 0 && ioctl(m, TIOCSETD, &disc))
    {
        err = errno;
        close(m);
        close(s);
        return err;
    }
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawn_file_actions_addclose(&fa, s);
    posix_spawn_file_actions_addclose(&fa, m);
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    err = search ? posix_spawnp(pid, argv[0], &fa, &at, argv, NULL)
                 : posix_spawn(pid, argv[0], &fa, &at, argv, NULL);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(s);
    if (err)
    {
        close(m);
        return err;
    }
    *master = m;
    out_reset();
    return 0;
}

static int spawn_child(int *master, pid_t *pid, const char *mode,
                       const struct winsize *ws, int disc)
{
    char *argv[] = { self, "child", (char *)mode, NULL };

    return spawn_on(master, pid, argv, ws, disc);
}

static int reap_within(pid_t pid, int *status, int ms)
{
    double end = now_ms() + ms;

    for (;;)
    {
        pid_t r = waitpid(pid, status, WNOHANG);

        if (r == pid)
            return 1;
        if (r < 0 || now_ms() > end)
            return 0;
        sleep_ms(5);
    }
}

/* Ends a child a case gave up on. */
static void reap_hard(pid_t pid)
{
    int status;

    if (!reap_within(pid, &status, 10))
    {
        kill(pid, SIGKILL);
        reap_within(pid, &status, 3000);
    }
}

static int exited_with(int status, int code)
{
    return WIFEXITED(status) && WEXITSTATUS(status) == code;
}

/* --- The children --------------------------------------------------------- */

static volatile sig_atomic_t got_signal;

static void on_signal(int sig)
{
    got_signal = sig;
}

static void catch(int sig, int restart)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sa.sa_flags = restart ? SA_RESTART : 0;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

static int pattern_in(size_t i)  { return (int)((i * 7 + 3) & 255); }
static int pattern_out(size_t i) { return (int)((i * 11 + 5) & 255); }

static int child_main(const char *mode)
{
    char line[512];
    ssize_t n;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (!strcmp(mode, "console"))
    {
        BPTR con = Open("*", MODE_OLDFILE);
        char name[64] = "?";

        if (!con)
            return 2;
        Write(con, "CONSOLE-OK\n", 11);
        Close(con);
        if (ttyname_r(0, name, sizeof(name)))
            strcpy(name, "none");
        printf("ISATTY %d %d %d\n", isatty(0), isatty(1), isatty(2));
        printf("TTY %s.\n", name);
        return 0;
    }
    if (!strcmp(mode, "cooked"))
    {
        printf("PROMPT>");
        n = read(0, line, sizeof(line) - 1);
        if (n < 0)
            return 3;
        line[n] = 0;
        if (n && line[n - 1] == '\n')
            line[n - 1] = 0;
        printf("GOT[%s]\n", line);
        return 0;
    }
    if (!strcmp(mode, "raw"))
    {
        struct termios t;
        unsigned char c[3];
        int i;

        if (tcgetattr(0, &t))
            return 3;
        cfmakeraw(&t);
        if (tcsetattr(0, TCSANOW, &t))
            return 4;
        printf("RAW-READY\n");
        for (i = 0; i < 3; i++)
            if (read(0, &c[i], 1) != 1)
                return 5;
        printf("RAW %02x %02x %02x\n", c[0], c[1], c[2]);
        return 0;
    }
    if (!strcmp(mode, "poll"))
    {
        struct pollfd p = { 0, POLLIN, 0 };
        int r;

        printf("READY\n");
        r = poll(&p, 1, 5000);
        n = read(0, line, sizeof(line) - 1);
        line[n > 0 ? n : 0] = 0;
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = 0;
        printf("POLL %d %s %s\n", r, (p.revents & POLLIN) ? "in" : "none", line);
        return 0;
    }
    if (!strcmp(mode, "winsize"))
    {
        struct winsize w;
        double end;

        catch(SIGWINCH, 1);
        if (ioctl(0, TIOCGWINSZ, &w))
            return 3;
        printf("WS %d %d\n", w.ws_row, w.ws_col);
        printf("WAITWINCH\n");
        end = now_ms() + 3000;
        while (!got_signal && now_ms() < end)
            sleep_ms(10);
        if (ioctl(0, TIOCGWINSZ, &w))
            return 4;
        printf("%s %d %d\n", got_signal == SIGWINCH ? "WINCH" : "NOWINCH", w.ws_row, w.ws_col);
        return 0;
    }
    if (!strcmp(mode, "bye"))
    {
        printf("BYE\n");
        return 3;
    }
    if (!strcmp(mode, "hupign") || !strcmp(mode, "hupdie"))
    {
        if (!strcmp(mode, "hupign"))
            signal(SIGHUP, SIG_IGN);
        printf("WAITING\n");
        n = read(0, line, sizeof(line));
        if (n == 0)
            return 7;
        if (n < 0 && errno == EIO)
            return 8;
        return 9;
    }
    if (!strcmp(mode, "intr"))
    {
        catch(SIGINT, 0);
        printf("INTR-READY\n");
        n = read(0, line, sizeof(line));
        if (got_signal != SIGINT)
            return 9;
        return n < 0 && errno == EINTR ? 5 : 6;
    }
    if (!strcmp(mode, "intrdef"))
    {
        printf("INTR-READY\n");
        n = read(0, line, sizeof(line));
        return 9;
    }
    if (!strcmp(mode, "eof"))
    {
        printf("EOF-READY\n");
        for (;;)
        {
            n = read(0, line, sizeof(line));
            printf("LEN %d\n", (int)n);
            if (n <= 0)
                return n == 0 ? 0 : 3;
        }
    }
    if (!strcmp(mode, "sink"))
    {
        struct termios t;
        static unsigned char buf[4096];
        size_t got = 0, i;
        int ok = 1;

        if (tcgetattr(0, &t))
            return 3;
        cfmakeraw(&t);
        if (tcsetattr(0, TCSANOW, &t))
            return 3;
        write(1, "R", 1);
        while (got < MIB)
        {
            n = read(0, buf, sizeof(buf));
            if (n <= 0)
                return 5;
            for (i = 0; i < (size_t)n; i++)
                if (buf[i] != pattern_in(got + i))
                    ok = 0;
            /* a slow reader: a pause every 64 KiB */
            if ((got + n) / 65536 != got / 65536)
                sleep_ms(20);
            got += n;
        }
        for (got = 0; got < MIB; got += sizeof(buf))
        {
            for (i = 0; i < sizeof(buf); i++)
                buf[i] = pattern_out(got + i);
            if (write_all(1, buf, sizeof(buf)))
                return 6;
        }
        return ok ? 0 : 4;
    }
    return 1;
}

/* --- The cases ------------------------------------------------------------ */

static void case_console(void)
{
    const char *name = "child gets the slave as stdio and console (isatty, ttyname, Open(\"*\"))";
    char want[80], slave[64];
    int m, status, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "console", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (ptsname_r(m, slave, sizeof(slave)))
        strcpy(slave, "?");
    snprintf(want, sizeof(want), "TTY %s.", slave);
    if (!expect(m, "CONSOLE-OK", 3000))
        FAIL(name, "no output through Open(\"*\"): [%s]", shown());
    else if (!expect(m, "ISATTY 1 1 1", 3000))
        FAIL(name, "isatty: [%s]", shown());
    else if (!expect(m, want, 3000))
        FAIL(name, "wanted \"%s\": [%s]", want, shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_cooked(void)
{
    const char *name = "cooked line editing and echo";
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "cooked", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "PROMPT>", 3000))
        FAIL(name, "no prompt: [%s]", shown());
    else if (type(m, "abx\x7f" "c\r") || !expect(m, "GOT[abc]", 3000))
        FAIL(name, "line: [%s]", shown());
    else if (!find(out, outlen, "abx"))
        FAIL(name, "no echo: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_raw(void)
{
    const char *name = "raw byte at a time (cfmakeraw), no echo";
    int m, status = 0, err;
    const char *ready;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "raw", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "RAW-READY", 3000))
        FAIL(name, "child did not go raw: [%s]", shown());
    else if (type(m, "\x03" "a\r") || !expect(m, "RAW 03 61 0d", 3000))
        FAIL(name, "bytes: [%s]", shown());
    else if ((ready = find(out, outlen, "RAW-READY")) && find(ready, outlen - (ready - out), "a\r"))
        FAIL(name, "input echoed: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_poll(void)
{
    const char *name = "poll on master and slave";
    struct pollfd p;
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "poll", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    p.fd = m;
    p.events = POLLOUT;
    p.revents = 0;
    /* With its line end: that may come in a read of its own, and is not output of the wait. */
    if (!expect(m, "READY\r\n", 3000))
        FAIL(name, "no READY: [%s]", shown());
    else if (poll(&p, 1, 0) != 1 || !(p.revents & POLLOUT))
        FAIL(name, "master not writable: revents 0x%x", p.revents);
    else if (pump(m, 300) != -1)
        FAIL(name, "output while the child waits in poll(): [%s]", shown());
    else if (type(m, "x\r") || !expect(m, "POLL 1 in x", 3000))
        FAIL(name, "child poll: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_winsize(void)
{
    const char *name = "window size set on the master, seen by the child (TIOCGWINSZ, SIGWINCH)";
    struct winsize ws = { 33, 101, 0, 0 }, big = { 40, 120, 0, 0 };
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "winsize", &ws, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "WS 33 101", 3000))
        FAIL(name, "initial size: [%s]", shown());
    else if (!expect(m, "WAITWINCH", 3000))
        FAIL(name, "child: [%s]", shown());
    else if (ioctl(m, TIOCSWINSZ, &big))
        FAIL(name, "TIOCSWINSZ: %s", strerror(errno));
    else if (!expect(m, "WINCH 40 120", 4000))
        FAIL(name, "after the change: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_exit(void)
{
    const char *name = "end of file and POLLHUP on the master when the child exits";
    struct pollfd p;
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "bye", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "BYE", 3000))
        FAIL(name, "no output: [%s]", shown());
    else if (!expect_eof(m, 3000))
        FAIL(name, "no end of file: [%s]", shown());
    else if (p.fd = m, p.events = POLLIN, p.revents = 0, poll(&p, 1, 0) != 1 || !(p.revents & POLLHUP))
        FAIL(name, "poll revents 0x%x, no POLLHUP", p.revents);
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 3))
        FAIL(name, "exit status 0x%x, wanted exit 3", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_hangup(int ignore)
{
    const char *name = ignore ? "master closed: the child reads end of file (SIGHUP ignored)"
                              : "master closed: the child dies of SIGHUP";
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, ignore ? "hupign" : "hupdie", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "WAITING", 3000))
    {
        FAIL(name, "child: [%s]", shown());
        close(m);
        reap_hard(pid);
        return;
    }
    sleep_ms(100);
    close(m);
    if (!reap_within(pid, &status, 3000))
        FAIL(name, "child still running 3 s after the hangup");
    else if (ignore && !exited_with(status, 7) && !exited_with(status, 8))
        FAIL(name, "status 0x%x (7: EOF, 8: EIO, 9: other)", status);
    else if (!ignore && !(WIFSIGNALED(status) && WTERMSIG(status) == SIGHUP))
        FAIL(name, "status 0x%x", status);
    else
        PASS("%s (%s)", name, WIFSIGNALED(status) ? "signal"
                              : WEXITSTATUS(status) == 7 ? "EOF" : "EIO");
    reap_hard(pid);
}

static void case_intr(int handler)
{
    const char *name = handler ? "CTRL-C typed: SIGINT handler runs, read() fails with EINTR"
                               : "CTRL-C typed: the child dies of SIGINT";
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, handler ? "intr" : "intrdef", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "INTR-READY", 3000))
        FAIL(name, "child: [%s]", shown());
    else if (sleep_ms(100), type(m, "\x03"))
        FAIL(name, "write: %s", strerror(errno));
    else if (!reap_within(pid, &status, 3000))
        FAIL(name, "child still running 3 s after CTRL-C");
    else if (handler && !exited_with(status, 5))
        FAIL(name, "status 0x%x (6: no EINTR, 9: no handler)", status);
    else if (!handler && !(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT))
        FAIL(name, "status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_amigados_break(void)
{
    const char *name = "CTRL-C typed: an AmigaDOS command (C:Wait) gets the break";
    char *argv[] = { "C:Wait", "20", NULL };
    int m, status = 0, err;
    double t0;
    pid_t pid;

    if (access("C:Wait", F_OK))
    {
        SKIP(name, "no C:Wait");
        return;
    }
    if ((err = spawn_on(&m, &pid, argv, NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    sleep_ms(300);
    t0 = now_ms();
    if (type(m, "\x03"))
        FAIL(name, "write: %s", strerror(errno));
    else if (!reap_within(pid, &status, 2000))
        FAIL(name, "C:Wait still running 2 s after CTRL-C");
    else
        PASS("%s (exit %d after %d ms)", name, WIFEXITED(status) ? WEXITSTATUS(status) : -1,
             (int)(now_ms() - t0));
    reap_hard(pid);
    close(m);
}

static void case_tty_disc(void)
{
    const char *name = "TTYDISC: VEOF ends a line without newline, then end of file";
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "eof", NULL, TTYDISC)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "EOF-READY", 3000))
        FAIL(name, "child: [%s]", shown());
    else if (type(m, "hi\x04") || !expect(m, "LEN 2", 3000))
        FAIL(name, "partial line: [%s]", shown());
    else if (type(m, "\x04") || !expect(m, "LEN 0", 3000))
        FAIL(name, "end of file: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "exit status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_megabyte(void)
{
    const char *name = "1 MiB each way, slow reader on both sides";
    static unsigned char buf[4096];
    int m, status = 0, err, ok = 1;
    size_t done, i;
    double t0;
    pid_t pid;

    if ((err = spawn_child(&m, &pid, "sink", NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "R", 3000))
    {
        FAIL(name, "child did not go raw: [%s]", shown());
        goto end;
    }
    t0 = now_ms();
    for (done = 0; done < MIB; done += sizeof(buf))
    {
        for (i = 0; i < sizeof(buf); i++)
            buf[i] = pattern_in(done + i);
        if (write_all(m, buf, sizeof(buf)))
        {
            FAIL(name, "write at %lu: %s", (unsigned long)done, strerror(errno));
            goto end;
        }
    }
    for (done = 0; done < MIB; )
    {
        struct pollfd p = { m, POLLIN, 0 };
        ssize_t n;

        if (poll(&p, 1, 5000) != 1)
        {
            FAIL(name, "no output after %lu bytes", (unsigned long)done);
            goto end;
        }
        n = read(m, buf, sizeof(buf));
        if (n <= 0)
        {
            FAIL(name, "read at %lu: %d", (unsigned long)done, (int)n);
            goto end;
        }
        for (i = 0; i < (size_t)n; i++)
            if (buf[i] != pattern_out(done + i))
                ok = 0;
        if ((done + n) / 65536 != done / 65536)
            sleep_ms(20);
        done += n;
    }
    if (!ok)
        FAIL(name, "output bytes differ");
    else if (!reap_within(pid, &status, 5000) || !exited_with(status, 0))
        FAIL(name, "child status 0x%x (4: input bytes differ)", status);
    else
        PASS("%s (%d ms)", name, (int)(now_ms() - t0));
end:
    reap_hard(pid);
    close(m);
}

static void case_nonblock(void)
{
    const char *name = "O_NONBLOCK master: EAGAIN with nothing to read";
    char c;
    int m, s, flags;

    if (openpty(&m, &s, NULL, NULL, NULL))
    {
        FAIL(name, "openpty: %s", strerror(errno));
        return;
    }
    flags = fcntl(m, F_GETFL);
    if (flags == -1 || fcntl(m, F_SETFL, flags | O_NONBLOCK))
        FAIL(name, "fcntl: %s", strerror(errno));
    else if (read(m, &c, 1) != -1 || errno != EAGAIN)
        FAIL(name, "read: errno %d", errno);
    else if (write(s, "z", 1) != 1)
        FAIL(name, "slave write: %s", strerror(errno));
    else if (read(m, &c, 1) != 1 || c != 'z')
        FAIL(name, "read after a write failed");
    else
        PASS("%s", name);
    close(s);
    close(m);
}

static void case_dos_handles(void)
{
    const char *name = "plain DOS handles: Open(\"PTY:\"), slave by unit, SetMode, WaitForChar, hangup";
    struct TTYInfo info;
    char slave[32], buf[16];
    BPTR mh, sh = BNULL;
    LONG n = 0;

    mh = Open("PTY:", MODE_READWRITE);
    if (!mh)
    {
        FAIL(name, "Open(\"PTY:\"): error %ld", (long)IoErr());
        return;
    }
    {
        struct FileHandle *fh = BADDR(mh);

        if (!DoPkt(fh->fh_Type, ACTION_TTY_INFO, fh->fh_Arg1, (SIPTR)&info, 0, 0, 0))
        {
            FAIL(name, "ACTION_TTY_INFO: error %ld", (long)IoErr());
            goto end;
        }
    }
    snprintf(slave, sizeof(slave), "PTY:%ld", (long)info.ti_Unit);
    sh = Open(slave, MODE_OLDFILE);
    if (!sh)
        FAIL(name, "Open(\"%s\"): error %ld", slave, (long)IoErr());
    else if (!IsInteractive(sh) || !IsInteractive(mh))
        FAIL(name, "not interactive");
    else if (!SetMode(sh, 1))
        FAIL(name, "SetMode(1) failed");
    else if (WaitForChar(sh, 100000))
        FAIL(name, "WaitForChar true with no input");
    else if (Write(mh, "q", 1) != 1 || !WaitForChar(sh, 1000000))
        FAIL(name, "WaitForChar false after input");
    else if (Read(sh, buf, 1) != 1 || buf[0] != 'q')
        FAIL(name, "slave Read");
    else if (Write(sh, "hi\n", 3) != 3 || (n = Read(mh, buf, sizeof(buf))) < 3
             || memcmp(buf, "hi\r\n", 4))
        FAIL(name, "master Read: %ld bytes", (long)n);
    else
    {
        Close(sh);
        sh = BNULL;
        n = Read(mh, buf, sizeof(buf));
        if (n != 0)
            FAIL(name, "master Read after the slave closed: %ld", (long)n);
        else
            PASS("%s", name);
    }
end:
    if (sh)
        Close(sh);
    Close(mh);
}

static void case_amigados_commands(void)
{
    const char *name = "AmigaDOS commands as children: Dir and List";
    char *dir[] = { "C:Dir", "T:ptytest", NULL };
    char *list[] = { "C:List", "T:ptytest", NULL };
    int m, status = 0, err;
    BPTR lock, fh;
    pid_t pid;

    if (access("C:Dir", F_OK) || access("C:List", F_OK))
    {
        SKIP(name, "no C:Dir or C:List");
        return;
    }
    lock = CreateDir("T:ptytest");
    if (lock)
        UnLock(lock);
    fh = Open("T:ptytest/ptyfile.txt", MODE_NEWFILE);
    if (!fh)
    {
        SKIP(name, "cannot write T:");
        return;
    }
    Write(fh, "x", 1);
    Close(fh);

    if ((err = spawn_on(&m, &pid, dir, NULL, -1)))
        FAIL(name, "spawn Dir: %s", strerror(err));
    else if (!expect(m, "ptyfile.txt", 3000) || !expect_eof(m, 3000))
        FAIL(name, "Dir: [%s]", shown());
    else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
        FAIL(name, "Dir status 0x%x", status);
    else
    {
        reap_hard(pid);
        close(m);
        if ((err = spawn_on(&m, &pid, list, NULL, -1)))
        {
            FAIL(name, "spawn List: %s", strerror(err));
            goto cleanup;
        }
        if (!expect(m, "ptyfile.txt", 3000) || !expect_eof(m, 3000))
            FAIL(name, "List: [%s]", shown());
        else if (!reap_within(pid, &status, 3000) || !exited_with(status, 0))
            FAIL(name, "List status 0x%x", status);
        else
            PASS("%s", name);
    }
    reap_hard(pid);
    close(m);
cleanup:
    DeleteFile("T:ptytest/ptyfile.txt");
    DeleteFile("T:ptytest");
}

static void case_shell(void)
{
    const char *name = "a Shell on the slave runs a typed command and ends with EndCLI";
    char slave[32];
    BPTR in, outh;
    LONG rc;
    int m, s;

    if (openpty(&m, &s, slave, NULL, NULL))
    {
        FAIL(name, "openpty: %s", strerror(errno));
        return;
    }
    close(s);
    out_reset();
    {
        /* The DOS name, whatever the path mode: PTY:<unit> */
        const char *unit = strrchr(slave, '/') ? strrchr(slave, '/') + 1 : strchr(slave, ':') + 1;
        char amiga[32];

        snprintf(amiga, sizeof(amiga), "PTY:%s", unit);
        in = Open(amiga, MODE_OLDFILE);
        outh = Open(amiga, MODE_OLDFILE);
    }
    if (!in || !outh)
    {
        FAIL(name, "slave Open: error %ld", (long)IoErr());
        if (in)
            Close(in);
        if (outh)
            Close(outh);
        close(m);
        return;
    }
    rc = SystemTags("",
        SYS_Input,     (IPTR)in,
        SYS_Output,    (IPTR)outh,
        SYS_CliType,   CLI_NEWCLI,
        SYS_UserShell, TRUE,
        SYS_Asynch,    TRUE,
        NP_Name,       (IPTR)"PtyTest Shell",
        TAG_DONE);
    if (rc == -1)
    {
        FAIL(name, "SystemTags: error %ld", (long)IoErr());
        Close(in);
        Close(outh);
        close(m);
        return;
    }
    if (!expect(m, ">", 5000))
        FAIL(name, "no prompt: [%s]", shown());
    else if (type(m, "Echo \"PTY\" \"SHELL-OK\"\r") || !expect(m, "PTY SHELL-OK", 5000))
        FAIL(name, "command: [%s]", shown());
    else if (type(m, "EndCLI\r") || !expect_eof(m, 5000))
        FAIL(name, "no end of file after EndCLI: [%s]", shown());
    else
        PASS("%s", name);
    close(m);
}

/* What a terminal emulator does for an AmigaDOS user: posix_spawnp() of
   the user shell, which has no file of its own, with the slave as stdio. */
static void case_spawn_shell(void)
{
    const char *name = "posix_spawnp(Shell) on the slave: typed command, EndCLI ends that pid with 0";
    char *argv[] = { "Shell", NULL };
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_on(&m, &pid, argv, NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, ">", 5000))
        FAIL(name, "no prompt: [%s]", shown());
    else if (type(m, "Echo \"PTY\" \"SPAWN-SHELL-OK\"\r") || !expect(m, "PTY SPAWN-SHELL-OK", 5000))
        FAIL(name, "command: [%s]", shown());
    else if (type(m, "EndCLI\r") || !reap_within(pid, &status, 5000))
        FAIL(name, "pid %ld still running after EndCLI: [%s]", (long)pid, shown());
    else if (!exited_with(status, 0))
        FAIL(name, "status 0x%x after EndCLI", status);
    else if (!expect_eof(m, 5000))
        FAIL(name, "no end of file after the Shell ended: [%s]", shown());
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

/* A terminal emulator closing its window: the master goes away. */
static void case_spawn_shell_hangup(void)
{
    const char *name = "posix_spawnp(Shell): closing the master ends the Shell";
    char *argv[] = { "Shell", NULL };
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_on(&m, &pid, argv, NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, ">", 5000))
    {
        FAIL(name, "no prompt: [%s]", shown());
        close(m);
    }
    else
    {
        close(m);
        if (!reap_within(pid, &status, 5000))
            FAIL(name, "pid %ld still running 5 s after the master closed", (long)pid);
        else
            PASS("%s (status 0x%x)", name, status);
    }
    reap_hard(pid);
}

static void case_spawn_shell_command(void)
{
    const char *name = "posix_spawnp(Shell, command) runs it and ends with its return code";
    char *argv[] = { "Shell", "Assign", "PTYTEST-NO-SUCH-VOLUME:", "EXISTS", NULL };
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_on(&m, &pid, argv, NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!reap_within(pid, &status, 5000))
        FAIL(name, "pid %ld still running: [%s]", (long)pid, shown());
    else if (!exited_with(status, RETURN_WARN))
        FAIL(name, "status 0x%x, expected exit %d: [%s]", status, RETURN_WARN, shown());
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_spawn_shell_c(void)
{
    const char *name = "posix_spawnp(Shell -c line) runs the line whole, as $SHELL -c does";
    char *argv[] = { "Shell", "-c", "Echo \"C-LINE\" \"OK\"", NULL };
    int m, status = 0, err;
    pid_t pid;

    if ((err = spawn_on(&m, &pid, argv, NULL, -1)))
    {
        FAIL(name, "spawn: %s", strerror(err));
        return;
    }
    if (!expect(m, "C-LINE OK", 5000))
        FAIL(name, "no output: [%s]", shown());
    else if (!reap_within(pid, &status, 5000))
        FAIL(name, "pid %ld still running: [%s]", (long)pid, shown());
    else if (!exited_with(status, 0))
        FAIL(name, "status 0x%x", status);
    else
        PASS("%s", name);
    reap_hard(pid);
    close(m);
}

static void case_rounds(void)
{
    const char *name = "100 open/close rounds leave memory flat";
    ULONG before = 0, after;
    int round, m, s;
    char c;

    for (round = 0; round < 110; round++)
    {
        if (round == 10)
        {
            sleep_ms(500);
            before = AvailMem(MEMF_ANY);
        }
        if (openpty(&m, &s, NULL, NULL, NULL))
        {
            FAIL(name, "openpty in round %d: %s", round, strerror(errno));
            return;
        }
        if (write(s, "r", 1) != 1 || read(m, &c, 1) != 1 || c != 'r')
        {
            FAIL(name, "round %d: no byte through", round);
            close(s);
            close(m);
            return;
        }
        close(s);
        close(m);
    }
    sleep_ms(500);
    after = AvailMem(MEMF_ANY);
    if (after + 65536 < before)
        FAIL(name, "%ld bytes fewer free", (long)(before - after));
    else
        PASS("%s (%ld bytes difference)", name, (long)after - (long)before);
}

int main(int argc, char **argv)
{
    BPTR probe;

    self = argv[0];
    /* Children are this program by its full name: a bare name would be
       looked up in the path. */
    if (!strchr(self, '/') && !strchr(self, ':'))
    {
        static char full[512];

        if (NameFromLock(GetProgramDir(), (STRPTR)full, sizeof(full))
            && AddPart((STRPTR)full, (CONST_STRPTR)FilePart((CONST_STRPTR)self), sizeof(full)))
            self = full;
    }
    if (argc >= 3 && !strcmp(argv[1], "child"))
        return child_main(argv[2]);

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    probe = Open("PTY:", MODE_READWRITE);
    if (!probe)
    {
        printf("[PTY] FAIL PTY: is not mounted (error %ld)\n", (long)IoErr());
        printf("[PTY] result=FAIL pass=0 fail=1 skip=0\n");
        return RETURN_ERROR;
    }
    Close(probe);

    case_console();
    case_cooked();
    case_raw();
    case_poll();
    case_winsize();
    case_exit();
    case_hangup(1);
    case_hangup(0);
    case_intr(1);
    case_intr(0);
    case_amigados_break();
    case_tty_disc();
    case_megabyte();
    case_nonblock();
    case_dos_handles();
    case_amigados_commands();
    case_shell();
    case_spawn_shell();
    case_spawn_shell_hangup();
    case_spawn_shell_command();
    case_spawn_shell_c();
    case_rounds();

    printf("[PTY] result=%s pass=%d fail=%d skip=%d\n",
           failed ? "FAIL" : "PASS", passed, failed, skipped);
    return failed ? RETURN_ERROR : RETURN_OK;
}
