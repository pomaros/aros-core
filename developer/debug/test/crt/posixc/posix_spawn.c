/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 *
 * posix_spawn() with redirected streams, a changed directory, a missing
 * program, concurrent spawns from threads, a wait from another thread and
 * kill(). The children are this program, started with a mode argument.
 * One PASS or FAIL line per case; the result is RETURN_FAIL on any failure. */

#include <proto/dos.h>
#include <dos/dos.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define LOOPS 8
#define CWD_DIR "RAM:posix_spawn_cwd"

extern char **environ;

static char self[512];
static int failures;

static void result(const char *name, int ok, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void result(const char *name, int ok, const char *fmt, ...)
{
    va_list args;

    printf("%s %s", ok ? "PASS" : "FAIL", name);
    if (!ok && fmt)
    {
        printf(": ");
        va_start(args, fmt);
        vprintf(fmt, args);
        va_end(args);
    }
    printf("\n");
    fflush(stdout);
    if (!ok)
        failures++;
}

/* ---- child modes ---------------------------------------------------- */

static int write_all(int fd, const char *data, size_t length)
{
    while (length)
    {
        ssize_t n = write(fd, data, length);
        if (n <= 0)
            return -1;
        data += n;
        length -= n;
    }
    return 0;
}

static volatile sig_atomic_t interrupted;
static void on_sigint(int sig)
{
    (void)sig;
    interrupted = 1;
}

static int child(int argc, char **argv)
{
    const char *mode = argv[1];

    if (!strcmp(mode, "child-echo") && argc == 4)
    {
        /* argv[2] to stdout, return argv[3] */
        if (write_all(STDOUT_FILENO, argv[2], strlen(argv[2])))
            return 99;
        return atoi(argv[3]);
    }
    if (!strcmp(mode, "child-count"))
    {
        /* the number of bytes on stdin up to end of file */
        char buffer[64];
        int total = 0;
        ssize_t n;

        while ((n = read(STDIN_FILENO, buffer, sizeof(buffer))) > 0)
            total += n;
        return n < 0 ? 99 : total;
    }
    if (!strcmp(mode, "child-pwd"))
    {
        char buffer[512];

        if (!getcwd(buffer, sizeof(buffer)))
            return 99;
        return write_all(STDOUT_FILENO, buffer, strlen(buffer)) ? 99 : 0;
    }
    if (!strcmp(mode, "child-sleep") && argc == 4)
    {
        usleep(atoi(argv[2]) * 1000);
        return atoi(argv[3]);
    }
    if (!strcmp(mode, "child-break"))
    {
        /* Report readiness, then wait for the break kill() sends. */
        sigset_t none;

        signal(SIGINT, on_sigint);
        sigemptyset(&none);
        if (write_all(STDOUT_FILENO, "ready\n", 6))
            return 99;
        close(STDOUT_FILENO);
        sigsuspend(&none);
        return interrupted ? 42 : 1;
    }
    return 98;
}

/* ---- helpers -------------------------------------------------------- */

/* A pipe whose ends are not inherited by children unless dup2'ed. */
static int cloexec_pipe(int fds[2])
{
    if (pipe(fds))
        return -1;
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) || fcntl(fds[1], F_SETFD, FD_CLOEXEC))
    {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    return 0;
}

static ssize_t read_all(int fd, char *buffer, size_t size)
{
    size_t total = 0;
    ssize_t n;

    while (total < size - 1 && (n = read(fd, buffer + total, size - 1 - total)) > 0)
        total += n;
    buffer[total] = '\0';
    return n < 0 ? -1 : (ssize_t)total;
}

/* Spawns this program with mode arguments and stdout to a pipe (when out
   is given), returns posix_spawn()'s result. */
static int spawn_self(pid_t *pid, char *const args[], int *out, int in,
                      posix_spawn_file_actions_t *extra)
{
    posix_spawn_file_actions_t local, *actions = extra ? extra : &local;
    int fds[2] = { -1, -1 }, error;

    if (!extra)
        posix_spawn_file_actions_init(&local);
    if (out)
    {
        if (cloexec_pipe(fds))
            return errno;
        posix_spawn_file_actions_adddup2(actions, fds[1], STDOUT_FILENO);
    }
    if (in >= 0)
        posix_spawn_file_actions_adddup2(actions, in, STDIN_FILENO);
    error = posix_spawn(pid, self, actions, NULL, args, environ);
    if (!extra)
        posix_spawn_file_actions_destroy(&local);
    if (out)
    {
        close(fds[1]);
        if (error)
            close(fds[0]);
        else
            *out = fds[0];
    }
    return error;
}

/* waitpid() with WNOHANG until the child exits or seconds pass. */
static pid_t wait_bounded(pid_t pid, int *status, int seconds)
{
    int i;

    for (i = 0; i < seconds * 50; i++)
    {
        pid_t got = waitpid(pid, status, WNOHANG);
        if (got != 0)
            return got;
        usleep(20000);
    }
    return 0;
}

/* ---- cases ---------------------------------------------------------- */

static void case_stdout(void)
{
    char *args[] = { self, "child-echo", "hello from the child\n", "7", NULL };
    char buffer[128];
    pid_t pid = -1;
    int out = -1, status = -1, error;
    ssize_t n;

    error = spawn_self(&pid, args, &out, -1, NULL);
    if (error)
    {
        result("stdout-pipe", 0, "posix_spawn: %s", strerror(error));
        return;
    }
    n = read_all(out, buffer, sizeof(buffer)); /* returns at end of file */
    close(out);
    if (waitpid(pid, &status, 0) != pid)
        result("stdout-pipe", 0, "waitpid: %s", strerror(errno));
    else
        result("stdout-pipe",
            n == 21 && !strcmp(buffer, "hello from the child\n") &&
            WIFEXITED(status) && WEXITSTATUS(status) == 7,
            "read %d \"%s\", status 0x%x", (int)n, buffer, status);
}

static void case_stdin(void)
{
    char *args[] = { self, "child-count", NULL };
    const char *data = "twenty-three bytes here";
    pid_t pid = -1;
    int fds[2], status = -1, error;

    if (cloexec_pipe(fds))
    {
        result("stdin-pipe", 0, "pipe: %s", strerror(errno));
        return;
    }
    error = spawn_self(&pid, args, NULL, fds[0], NULL);
    close(fds[0]);
    if (error)
    {
        close(fds[1]);
        result("stdin-pipe", 0, "posix_spawn: %s", strerror(error));
        return;
    }
    write_all(fds[1], data, strlen(data));
    close(fds[1]); /* the child's stdin reaches end of file */
    if (wait_bounded(pid, &status, 20) != pid)
        result("stdin-pipe", 0, "child did not see end of file");
    else
        result("stdin-pipe", WIFEXITED(status) && WEXITSTATUS(status) == 23,
            "status 0x%x", status);
}

static void case_chdir(void)
{
    char *args[] = { self, "child-pwd", NULL };
    char expected[512], actual[512], previous[512];
    posix_spawn_file_actions_t actions;
    pid_t pid = -1;
    int out = -1, status = -1, error;

    mkdir(CWD_DIR, 0777);
    if (!getcwd(previous, sizeof(previous)) || chdir(CWD_DIR) ||
        !getcwd(expected, sizeof(expected)) || chdir(previous))
    {
        result("addchdir", 0, "setup: %s", strerror(errno));
        return;
    }
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addchdir_np(&actions, CWD_DIR);
    error = spawn_self(&pid, args, &out, -1, &actions);
    posix_spawn_file_actions_destroy(&actions);
    if (error)
    {
        result("addchdir", 0, "posix_spawn: %s", strerror(error));
        return;
    }
    read_all(out, actual, sizeof(actual));
    close(out);
    waitpid(pid, &status, 0);
    getcwd(previous, sizeof(previous));
    result("addchdir",
        WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strcmp(actual, expected),
        "child in \"%s\", expected \"%s\", status 0x%x", actual, expected, status);
}

static void case_missing(void)
{
    char *args[] = { "no-such-program", NULL };
    pid_t pid = 12345;
    int error, error_p;

    error = posix_spawn(&pid, "RAM:no-such-program", NULL, NULL, args, environ);
    error_p = posix_spawnp(&pid, "no-such-program-in-path", NULL, NULL, args, environ);
    result("missing-program", error == ENOENT && error_p == ENOENT && pid == 12345,
        "posix_spawn %d (%s), posix_spawnp %d (%s), pid %d",
        error, strerror(error), error_p, strerror(error_p), (int)pid);
}

static void case_action_errors(void)
{
    char *args[] = { self, "child-echo", "x", "0", NULL };
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    pid_t pid = 12345;
    int open_error, group_error, bad_fd;

    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO,
        "RAM:no-such-dir/no-such-file", O_RDONLY, 0);
    open_error = posix_spawn(&pid, self, &actions, NULL, args, environ);
    posix_spawn_file_actions_destroy(&actions);

    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    group_error = posix_spawn(&pid, self, NULL, &attr, args, environ);
    posix_spawnattr_destroy(&attr);

    posix_spawn_file_actions_init(&actions);
    bad_fd = posix_spawn_file_actions_addclose(&actions, -1);
    posix_spawn_file_actions_destroy(&actions);

    result("action-errors",
        open_error == ENOENT && group_error == ENOTSUP && bad_fd == EBADF && pid == 12345,
        "addopen %d, SETPGROUP %d, addclose(-1) %d, pid %d",
        open_error, group_error, bad_fd, (int)pid);
}

struct spawner {
    pthread_t thread;
    int index;
    int failures;
    char detail[160];
};

static void *spawner(void *data)
{
    struct spawner *s = data;
    int i;

    for (i = 0; i < LOOPS; i++)
    {
        char text[32], code[8], buffer[64];
        char *args[] = { self, "child-echo", text, code, NULL };
        pid_t pid = -1;
        int out = -1, status = -1, error;

        snprintf(text, sizeof(text), "thread %d round %d\n", s->index, i);
        snprintf(code, sizeof(code), "%d", s->index * 10 + i);
        error = spawn_self(&pid, args, &out, -1, NULL);
        if (error)
        {
            snprintf(s->detail, sizeof(s->detail), "round %d: %s", i, strerror(error));
            s->failures++;
            continue;
        }
        read_all(out, buffer, sizeof(buffer));
        close(out);
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
            WEXITSTATUS(status) != s->index * 10 + i || strcmp(buffer, text))
        {
            snprintf(s->detail, sizeof(s->detail),
                "round %d: read \"%s\" status 0x%x", i, buffer, status);
            s->failures++;
        }
    }
    return NULL;
}

static void case_threads(void)
{
    struct spawner s[2];
    int i, failed = 0;

    memset(s, 0, sizeof(s));
    for (i = 0; i < 2; i++)
    {
        s[i].index = i + 1;
        if (pthread_create(&s[i].thread, NULL, spawner, &s[i]))
        {
            result("two-threads", 0, "pthread_create failed");
            return;
        }
    }
    for (i = 0; i < 2; i++)
    {
        pthread_join(s[i].thread, NULL);
        failed += s[i].failures;
    }
    result("two-threads", !failed, "%d failures: %s / %s", failed,
        s[0].detail, s[1].detail);
}

struct waiter {
    pid_t pid, got;
    int status, error;
};

static void *waiter(void *data)
{
    struct waiter *w = data;

    w->got = waitpid(w->pid, &w->status, 0);
    w->error = errno;
    return NULL;
}

static void case_other_thread(void)
{
    char *args[] = { self, "child-sleep", "400", "20", NULL };
    struct waiter w = { -1, -1, -1, 0 };
    pthread_t thread;
    pid_t early;
    int error;

    error = spawn_self(&w.pid, args, NULL, -1, NULL);
    if (error)
    {
        result("wait-other-thread", 0, "posix_spawn: %s", strerror(error));
        return;
    }
    early = waitpid(w.pid, NULL, WNOHANG); /* still sleeping */
    if (pthread_create(&thread, NULL, waiter, &w))
    {
        result("wait-other-thread", 0, "pthread_create failed");
        return;
    }
    pthread_join(thread, NULL);
    result("wait-other-thread",
        early == 0 && w.got == w.pid && WIFEXITED(w.status) && WEXITSTATUS(w.status) == 20,
        "WNOHANG gave %d, thread got %d (%s) status 0x%x",
        (int)early, (int)w.got, strerror(w.error), w.status);
}

static void case_kill(void)
{
    char *args[] = { self, "child-break", NULL };
    char buffer[16];
    pid_t pid = -1, got;
    int out = -1, status = -1, error, alive, after, after_errno;

    error = spawn_self(&pid, args, &out, -1, NULL);
    if (error)
    {
        result("kill", 0, "posix_spawn: %s", strerror(error));
        return;
    }
    /* "ready": the child is about to wait. Its launcher keeps the pipe
       open until it exits, so read the line, not up to end of file. */
    {
        size_t n = 0;
        while (n < sizeof(buffer) - 1 && read(out, buffer + n, 1) == 1 &&
               buffer[n++] != '\n')
            ;
        buffer[n] = '\0';
    }
    alive = kill(pid, 0);
    if (kill(pid, SIGTERM))
    {
        result("kill", 0, "kill: %s", strerror(errno));
        return;
    }
    got = wait_bounded(pid, &status, 20);
    close(out);
    after = kill(pid, 0);
    after_errno = errno;
    result("kill",
        !strcmp(buffer, "ready\n") && alive == 0 && got == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42 &&
        after == -1 && after_errno == ESRCH,
        "read \"%s\", kill(0) before %d, wait %d status 0x%x, kill(0) after %d (errno %d)",
        buffer, alive, (int)got, status, after, after_errno);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strncmp(argv[1], "child-", 6))
        return child(argc, argv);

    if (!NameFromLock(GetProgramDir(), self, sizeof(self)) ||
        !AddPart(self, FilePart(argv[0]), sizeof(self)))
    {
        printf("FAIL setup: cannot name this program\n");
        return RETURN_FAIL;
    }

    case_stdout();
    case_stdin();
    case_chdir();
    case_missing();
    case_action_errors();
    case_threads();
    case_other_thread();
    case_kill();

    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? RETURN_FAIL : RETURN_OK;
}
