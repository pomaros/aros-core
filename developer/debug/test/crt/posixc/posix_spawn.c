/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 *
 * posix_spawn() with redirected streams, a changed directory, a missing
 * program, concurrent spawns from threads, a wait from another thread and
 * kill(), programs that cannot be loaded, and the program search of
 * posix_spawnp() and execvp(). The children are this program, or copies of
 * it, started with a mode argument.
 * One PASS or FAIL line per case; the result is RETURN_FAIL on any failure. */

#include <proto/dos.h>
#include <proto/exec.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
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
static void on_signal(int sig)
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
    if (!strcmp(mode, "child-spawnp") && argc == 4)
    {
        /* posix_spawnp(argv[2]) in echo mode returning argv[3]; returns
           the grandchild's code, or 100 + the spawn error */
        char *args[] = { argv[2], "child-echo", "", argv[3], NULL };
        pid_t pid;
        int status = -1, error;

        error = posix_spawnp(&pid, argv[2], NULL, NULL, args, environ);
        if (error)
            return 100 + error;
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
            return 99;
        return WEXITSTATUS(status);
    }
    if (!strcmp(mode, "child-break"))
    {
        /* Report readiness, then wait for the SIGTERM kill() sends: its
           handler ends sigsuspend(). */
        sigset_t none;

        signal(SIGTERM, on_signal);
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
    /* errno is printed, not checked: on the Darwin hosted target a
       library's errno does not reach the program. */
    result("kill",
        !strcmp(buffer, "ready\n") && alive == 0 && got == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42 &&
        after == -1,
        "read \"%s\", kill(0) before %d, wait %d status 0x%x, kill(0) after %d (errno %d)",
        buffer, alive, (int)got, status, after, after_errno);
}

/* ---- program search ------------------------------------------------- */

#define SHELL_DIR "RAM:spawn_shell"
#define VOL_DIR   "RAM:spawn_vol"
#define DIR_FIRST "RAM:spawn_dirfirst"
#define REL_DIR   "spawn_rel"
#define NOEXEC_DIR "RAM:spawn_noexec"

/* A copy of this program under another name, executable. */
static int copy_self(const char *dir, const char *name)
{
    char target[512], buffer[4096];
    BPTR in, out;
    LONG n;
    int ok = 1;

    mkdir(dir, 0777);
    strcpy(target, dir);
    AddPart(target, name, sizeof(target));
    in = Open(self, MODE_OLDFILE);
    out = Open(target, MODE_NEWFILE);
    if (!in || !out)
        ok = 0;
    while (ok && (n = Read(in, buffer, sizeof(buffer))) > 0)
        ok = Write(out, buffer, n) == n;
    if (in)
        Close(in);
    if (out)
        Close(out);
    if (ok)
        SetProtection(target, 0); /* rwed */
    return ok;
}

/* An executable file target, holding the first length bytes of data. */
static int make_file(const char *target, const char *data, LONG length)
{
    BPTR out = Open(target, MODE_NEWFILE);
    int ok = out && Write(out, data, length) == length;

    if (out)
        Close(out);
    if (ok)
        SetProtection(target, 0); /* rwed */
    return ok;
}

/* What cannot be a program is refused by posix_spawn(); a program found to
   be damaged only while it is loaded ends with 127 and says so. */
static void case_unloadable(void)
{
    static const char target[] = "RAM:spawnprobe_unloadable";
    static const char text[] = "neither a program nor a script\n";
    static char head[8192];
    char *args[] = { (char *)target, NULL };
    posix_spawn_file_actions_t actions;
    char message[256] = "";
    BPTR in = Open(self, MODE_OLDFILE);
    LONG length = in ? Read(in, head, sizeof(head)) : 0;
    int text_error = -1, machine_error = -1, damaged_error = -1;
    int fds[2], status = -1;
    pid_t pid = 12345, untouched, got = -1;

    if (in)
        Close(in);
    if (length != sizeof(head) || !make_file(target, text, sizeof(text) - 1))
    {
        result("not-a-program", 0, "setup");
        return;
    }
    text_error = posix_spawn(&pid, target, NULL, NULL, args, environ);

    head[18] ^= 0x55; /* e_machine */
    if (make_file(target, head, length))
        machine_error = posix_spawn(&pid, target, NULL, NULL, args, environ);
    head[18] ^= 0x55;
    untouched = pid;
    result("not-a-program", text_error == ENOEXEC && machine_error == ENOEXEC &&
        untouched == 12345, "text %d, other machine %d, pid %d",
        text_error, machine_error, (int)untouched);

    /* A good header whose sections are cut off */
    if (!make_file(target, head, length) || cloexec_pipe(fds))
    {
        result("damaged-program", 0, "setup");
        return;
    }
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
    damaged_error = posix_spawn(&pid, target, &actions, NULL, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (!damaged_error)
    {
        read_all(fds[0], message, sizeof(message));
        got = wait_bounded(pid, &status, 10);
    }
    close(fds[0]);
    result("damaged-program", !damaged_error && got == pid &&
        WIFEXITED(status) && WEXITSTATUS(status) == 127 &&
        strstr(message, "spawnprobe_unloadable: cannot be loaded: "),
        "error %d, waitpid %d for %d, status 0x%x, message \"%s\"",
        damaged_error, (int)got, (int)pid, status, message);
    /* Nothing holds the file any more */
    result("damaged-released", unlink(target) == 0, "%s", strerror(errno));
}

/* Runs name through posix_spawnp() in echo mode, returns its exit code, or
   -1 with the spawn error in *error. */
static int spawnp_code(const char *name, int code, posix_spawn_file_actions_t *actions,
                       int *error)
{
    char number[16];
    char *args[] = { (char *)name, "child-echo", "", number, NULL };
    pid_t pid;
    int status = -1;

    sprintf(number, "%d", code);
    *error = posix_spawnp(&pid, name, actions, NULL, args, environ);
    if (*error)
        return -1;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -2;
    return WEXITSTATUS(status);
}

/* Adds dir at the end of this Process's Shell path, as C:Path ADD does. */
static BPTR *shell_path_add(const char *dir)
{
    struct CommandLineInterface *cli = Cli();
    BPTR *node, *last;

    if (!cli)
        return NULL;
    node = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);
    if (!node)
        return NULL;
    node[1] = Lock(dir, SHARED_LOCK);
    if (!node[1])
    {
        FreeVec(node);
        return NULL;
    }
    if (!cli->cli_CommandDir)
        cli->cli_CommandDir = MKBADDR(node);
    else
    {
        for (last = BADDR(cli->cli_CommandDir); last[0]; last = BADDR(last[0]))
            ;
        last[0] = MKBADDR(node);
    }
    return node;
}

static void shell_path_remove(BPTR *node)
{
    struct CommandLineInterface *cli = Cli();
    BPTR *prev;

    if (!node)
        return;
    if (BADDR(cli->cli_CommandDir) == node)
        cli->cli_CommandDir = node[0];
    else
    {
        for (prev = BADDR(cli->cli_CommandDir); prev && BADDR(prev[0]) != node; prev = BADDR(prev[0]))
            ;
        if (prev)
            prev[0] = node[0];
    }
    UnLock(node[1]);
    FreeVec(node);
}

struct shell_thread { int code, error; };

static void *spawnp_in_thread(void *data)
{
    struct shell_thread *t = data;

    t->code = spawnp_code("spawnprobe_shell", 36, NULL, &t->error);
    return NULL;
}

/* A thread spawns this program by full name; that child searches for a
   bare name, which only the Shell path it inherited can find. */
static void *grandchild_from_thread(void *data)
{
    struct shell_thread *t = data;
    char *args[] = { self, "child-spawnp", "spawnprobe_shell", "39", NULL };
    pid_t pid;
    int status = -1;

    t->error = posix_spawn(&pid, self, NULL, NULL, args, environ);
    if (t->error)
        return NULL;
    if (waitpid(pid, &status, 0) == pid && WIFEXITED(status))
        t->code = WEXITSTATUS(status);
    return NULL;
}

static void case_search(void)
{
    char previous[512], *saved = getenv("PATH");
    char *old_path = saved ? strdup(saved) : NULL;
    posix_spawn_file_actions_t actions;
    struct shell_thread t = { -1, -1 };
    pthread_t thread;
    BPTR *node;
    int code, error, status = -1;
    pid_t pid;

    if (!copy_self(SHELL_DIR, "spawnprobe_shell") || !copy_self(VOL_DIR, "spawnprobe_vol") ||
        !copy_self("RAM:" REL_DIR, "spawnprobe_rel"))
    {
        result("search-setup", 0, "cannot copy the program");
        return;
    }
    mkdir(DIR_FIRST, 0777);
    mkdir(DIR_FIRST "/spawnprobe_vol", 0777); /* a directory named like the program */

    /* Through the Shell path, with no PATH, from the main Process, from a
       pthread (which has no Shell of its own) and through execvp(). */
    unsetenv("PATH");
    node = shell_path_add(SHELL_DIR);
    code = spawnp_code("spawnprobe_shell", 31, NULL, &error);
    result("search-shell-path", node && code == 31, "code %d, error %d (%s)", code, error, strerror(error));
    if (pthread_create(&thread, NULL, spawnp_in_thread, &t) == 0)
        pthread_join(thread, NULL);
    result("search-shell-path-thread", t.code == 36, "code %d, error %d (%s)", t.code, t.error, strerror(t.error));
    /* execvp() shares the search; waitpid() gets the program's code. */
    pid = vfork();
    if (pid == 0)
    {
        char *args[] = { "spawnprobe_shell", "child-sleep", "1", "37", NULL };
        execvp("spawnprobe_shell", args);
        _exit(90);
    }
    status = -1;
    if (pid > 0)
        waitpid(pid, &status, 0);
    result("search-execvp-shell-path", pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 37,
        "pid %d, status 0x%x", (int)pid, status);
    pid = vfork();
    if (pid == 0)
    {
        execlp("spawnprobe_shell", "spawnprobe_shell", "child-sleep", "1", "38", (char *)NULL);
        _exit(90);
    }
    status = -1;
    if (pid > 0)
        waitpid(pid, &status, 0);
    result("search-execlp-shell-path", pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 38,
        "pid %d, status 0x%x", (int)pid, status);
    t.code = t.error = -1;
    if (pthread_create(&thread, NULL, grandchild_from_thread, &t) == 0)
        pthread_join(thread, NULL);
    result("search-thread-child-inherits-shell-path", t.error == 0 && t.code == 39,
        "spawn error %d, child code %d", t.error, t.code);
    shell_path_remove(node);

    /* The user shell finds a command through PATH alone. */
    setenv("PATH", "NoSuchVolume:bin;" SHELL_DIR, 1);
    {
        char *args[] = { "Shell", "-c", "spawnprobe_shell child-sleep 1 34", NULL };

        status = -1;
        error = posix_spawnp(&pid, "Shell", NULL, NULL, args, environ);
        if (!error)
            waitpid(pid, &status, 0);
        result("user-shell-searches-PATH", !error && WIFEXITED(status) && WEXITSTATUS(status) == 34,
            "error %d, status 0x%x", error, status);
    }

    /* A PATH entry naming a volume, after one that does not exist */
    setenv("PATH", "NoSuchVolume:bin;" VOL_DIR, 1);
    code = spawnp_code("spawnprobe_vol", 32, NULL, &error);
    result("search-path-volume", code == 32, "code %d, error %d (%s)", code, error, strerror(error));

    code = spawnp_code("spawnprobe_none", 0, NULL, &error);
    result("search-missing", code == -1 && error == ENOENT, "code %d, error %d (%s)", code, error, strerror(error));

    /* A file without the E bit is skipped; alone it gives EACCES */
    if (copy_self(NOEXEC_DIR, "spawnprobe_noexec"))
        SetProtection(NOEXEC_DIR "/spawnprobe_noexec", FIBF_EXECUTE);
    setenv("PATH", NOEXEC_DIR, 1);
    code = spawnp_code("spawnprobe_noexec", 0, NULL, &error);
    result("search-not-executable", code == -1 && error == EACCES, "code %d, error %d (%s)", code, error, strerror(error));

    /* The directory named spawnprobe_vol comes first and is skipped */
    setenv("PATH", DIR_FIRST ";" VOL_DIR, 1);
    code = spawnp_code("spawnprobe_vol", 33, NULL, &error);
    result("search-skips-directory", code == 33, "code %d, error %d (%s)", code, error, strerror(error));

    /* A relative entry means the caller's directory, not the one the file
       actions move the child to. */
    setenv("PATH", REL_DIR, 1);
    getcwd(previous, sizeof(previous));
    chdir("RAM:");
    mkdir(CWD_DIR, 0777);
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addchdir_np(&actions, CWD_DIR);
    code = spawnp_code("spawnprobe_rel", 34, &actions, &error);
    posix_spawn_file_actions_destroy(&actions);
    chdir(previous);
    result("search-relative-addchdir", code == 34, "code %d, error %d (%s)", code, error, strerror(error));

    if (old_path)
    {
        setenv("PATH", old_path, 1);
        free(old_path);
    }
    else
        unsetenv("PATH");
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
    case_unloadable();
    case_search();

    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? RETURN_FAIL : RETURN_OK;
}
