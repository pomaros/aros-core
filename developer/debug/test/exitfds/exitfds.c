/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    ExitFdsTest: a program that ends while one of its threads is blocked
    where the program's exit cannot end it (pthread parks such a worker)
    still gives back what POSIX exit() gives back: its descriptors are
    closed and its record locks released.

    The driver runs this program again as a child, one case at a time:
    the child opens what the case needs, starts a worker that blocks on
    it, and returns from main(). Then the other end is looked at:
    - pipe-*: the child starts this program as an observer, its stdin
      the read end of a pipe the child writes to, its stdout the write end
      of a pipe the child's worker reads. Once the child has ended the
      observer must read end of file, and its write must fail (no reader).
    - lock-*: the worker takes a record lock, then blocks in F_SETLKW on a
      range the driver holds, or in a read. The driver must then get the
      lock.
    - pty-*: the child opens a pseudo-terminal, starts this program on the
      slave (as a terminal emulator starts a shell) and its worker reads
      the master. The program on the slave must read end of file.
    The worker blocks in read(), in fread() (buffered DOS I/O), in poll()
    or in fcntl(F_SETLKW) or flock() for a lock the driver holds, as the
    case name says; in lock-spin it does not block at all but computes,
    still running on its CPU when the program ends. Once a lock case's child has ended, its file must also
    be closed: the driver can delete it. The observer and the
    program on the slave write what they saw to a file in T:.
    - lock-held: as lock-fread, the idle worker parked with its lock,
      and the program's C runtime is still open when the program ends,
      as when a library the program loaded opened it in the program's
      task (egl.library) and stays loaded. The next process started
      must still get the lock.
    - lock-heldthread: the same, the library loaded by a thread that has
      ended since. Its standard streams must still work.
    - lock-heldlinked: the same, a library the program is linked with: it
      opened the C runtime before the program's first instruction.

    - thread-*: two workers wait on a condition, where the program's exit
      can end them, and the program has loaded a shared library linked
      with a pthread of its own (mesa, egl.library), whose initialisation
      set how the threads of the process end. No task of the child may
      remain. In thread-end main() returns, in thread-exit a worker calls
      exit().

    Each case prints "[XFD] PASS name" or "[XFD] FAIL name: why"; the last
    line is "[XFD] result=PASS|FAIL pass=N fail=N". The PTY cases need
    L:pty-handler and DEVS:DOSDrivers/PTY mounted, the others PIPE:.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <aros/symbolsets.h>
#include <libraries/posixc.h>
#include <libraries/stdc.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

static char *self;
static int passed, failed;

#define PASS(name) do { printf("[XFD] PASS %s\n", name); passed++; } while (0)
#define FAIL(name, ...) do { printf("[XFD] FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); failed++; } while (0)

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&ts, NULL);
}

static void result_name(char *file, size_t size, const char *tag)
{
    snprintf(file, size, "T:xfds-%s", tag);
}

static void put_result(const char *file, const char *text)
{
    FILE *f = fopen(file, "w");

    if (f)
    {
        fputs(text, f);
        fclose(f);
    }
}

/* What the observer or the program on the slave saw, within ms */
static int get_result(const char *file, char *line, size_t size, int ms)
{
    FILE *f = NULL;
    int waited;

    for (waited = 0; waited < ms && !(f = fopen(file, "r")); waited += 100)
        sleep_ms(100);
    if (!f)
        return 0;
    /* written by fclose() in one go; let it be complete */
    sleep_ms(100);
    if (!fgets(line, size, f))
        line[0] = 0;
    fclose(f);
    unlink(file);
    return 1;
}

/* --- the child --- */

struct work
{
    const char *how;    /* read, fread, poll, lockwait, flock, spin, held, heldthread */
    int fd;
    int lockfd;
    volatile int ready;
};

static void *worker(void *arg)
{
    struct work *w = arg;
    char buf[16];

    if (w->lockfd >= 0)
    {
        struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 10 };

        if (fcntl(w->lockfd, F_SETLK, &fl))
            printf("[XFD] child: F_SETLK: %s\n", strerror(errno));
        if (!strcmp(w->how, "lockwait"))
        {
            fl.l_start = 20;
            w->ready = 1;
            fcntl(w->lockfd, F_SETLKW, &fl);
            printf("[XFD] child: F_SETLKW returned\n");
            return NULL;
        }
        if (!strcmp(w->how, "flock"))
        {
            w->ready = 1;
            flock(w->lockfd, LOCK_EX);
            printf("[XFD] child: flock returned\n");
            return NULL;
        }
        if (!strcmp(w->how, "spin"))
        {
            /* no call at all, so no cancellation or delivery point */
            static volatile unsigned long spins;

            w->ready = 1;
            for (;;)
                spins++;
        }
    }
    w->ready = 1;
    if (!strcmp(w->how, "read"))
        read(w->fd, buf, sizeof(buf));
    else if (!strcmp(w->how, "fread") || !strncmp(w->how, "held", 4))
    {
        FILE *f = fdopen(w->fd, "r");

        if (f)
            fread(buf, 1, sizeof(buf), f);
    }
    else if (!strcmp(w->how, "poll"))
    {
        struct pollfd p = { w->fd, POLLIN, 0 };

        poll(&p, 1, -1);
    }
    printf("[XFD] child: the worker's %s returned\n", w->how);
    return NULL;
}

/* Start this program in mode with in on its stdin, out on its stdout and
   stderr; close passes the child's other ends, which it must not hold. */
static int spawn_with(const char *mode, const char *file, int in, int out,
                      const int *close_fds, int nclose, int setsid)
{
    char *argv[] = { self, (char *)mode, (char *)file, NULL };
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    pid_t pid;
    int err, i;

    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in, 0);
    posix_spawn_file_actions_adddup2(&fa, out, 1);
    posix_spawn_file_actions_adddup2(&fa, out, 2);
    for (i = 0; i < nclose; i++)
        posix_spawn_file_actions_addclose(&fa, close_fds[i]);
    posix_spawnattr_init(&at);
    if (setsid)
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    err = posix_spawn(&pid, self, &fa, &at, argv, NULL);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    return err;
}

/* A library loaded by this thread, which keeps the C runtime open here. */
static void *loader(void *arg)
{
    *(struct PosixCBase **)arg = (struct PosixCBase *)OpenLibrary((CONST_STRPTR)"posixc.library", 0);
    return NULL;
}

/* A library the program is linked with is opened, and its initialisation
   run, before the C library starts the program. */
static int linked_library(void)
{
    CONST_STRPTR args = GetArgStr();

    if (args && strstr((const char *)args, "heldlinked"))
        OpenLibrary((CONST_STRPTR)"posixc.library", 0);
    return 1;
}
ADD2INIT(linked_library, 0);

/* child <kind> <how> <tag>: kind pipe, lock or pty */
static int child(const char *kind, const char *how, const char *tag)
{
    char file[64];
    struct work w = { how, -1, -1, 0 };
    pthread_t t;
    int err;

    result_name(file, sizeof(file), tag);
    if (!strcmp(kind, "pty"))
    {
        int m, s;

        if (openpty(&m, &s, NULL, NULL, NULL))
        {
            printf("[XFD] child: openpty: %s\n", strerror(errno));
            return 1;
        }
        {
            int fds[] = { s, m };
            if ((err = spawn_with("slave", file, s, s, fds, 2, 1)))
            {
                printf("[XFD] child: posix_spawn: %s\n", strerror(err));
                return 1;
            }
        }
        close(s);
        w.fd = m;
    }
    else if (!strcmp(kind, "pipe"))
    {
        /* a: the observer writes, the worker reads; b: the child writes,
           the observer reads */
        int a[2], b[2];

        if (pipe(a) || pipe(b))
        {
            printf("[XFD] child: pipe: %s\n", strerror(errno));
            return 1;
        }
        {
            int fds[] = { a[0], a[1], b[0], b[1] };
            if ((err = spawn_with("observer", file, b[0], a[1], fds, 4, 0)))
            {
                printf("[XFD] child: posix_spawn: %s\n", strerror(err));
                return 1;
            }
        }
        close(a[1]);
        close(b[0]);
        if (write(b[1], "x", 1) != 1)
            printf("[XFD] child: write: %s\n", strerror(errno));
        w.fd = a[0];
    }
    else
    {
        /* a pipe nobody writes to, for the worker to wait on */
        int p[2];

        if ((w.lockfd = open(file, O_RDWR)) < 0 || pipe(p))
        {
            printf("[XFD] child: open %s: %s\n", file, strerror(errno));
            return 1;
        }
        w.fd = p[0];
    }
    if (pthread_create(&t, NULL, worker, &w))
    {
        printf("[XFD] child: pthread_create failed\n");
        return 1;
    }
    while (!w.ready)
        sleep_ms(10);
    /* let the worker block, and the program it talks to start */
    sleep_ms(500);
    /* What a library's initialisation does when the program loads it: it
       opens the C runtime in the program's task, and keeps it open for as
       long as it stays loaded, past the program's end. */
    if (!strcmp(how, "held") && !OpenLibrary((CONST_STRPTR)"posixc.library", 0))
    {
        printf("[XFD] child: OpenLibrary posixc.library failed\n");
        return 1;
    }
    if (!strcmp(how, "heldthread"))
    {
        struct PosixCBase *held = NULL, *other = NULL;

        if (pthread_create(&t, NULL, loader, &held) || pthread_join(t, NULL) || !held ||
            pthread_create(&t, NULL, loader, &other) || pthread_join(t, NULL) || !other)
        {
            printf("[XFD] child: the loading thread failed\n");
            return 1;
        }
        /* each library's are its own: their state, and their end */
        if (fileno(held->_stdin) != 0 || fileno(held->_stdout) != 1 || fileno(held->_stderr) != 2 ||
            fwide(other->_stdout, -1) >= 0 || fwide(held->_stdout, 0) != 0 ||
            fclose(other->_stderr) || fcntl(2, F_GETFD) != -1 ||
            fputs("[XFD] child: the library writes\n", held->_stdout) == EOF)
        {
            printf("[XFD] child: the library lost its standard streams\n");
            return 1;
        }
    }
    return 0;
}

/* --- thread-* --- */

static pthread_mutex_t idle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t idle_cond = PTHREAD_COND_INITIALIZER;
static volatile int idle_workers, idle_exit;

static void *idler(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&idle_lock);
    idle_workers++;
    while (!idle_exit)
        pthread_cond_wait(&idle_cond, &idle_lock);
    idle_exit = 0;
    pthread_mutex_unlock(&idle_lock);
    exit(0);
}

/* The library's function knows none of the program's threads. */
static void not_mine(int returncode)
{
    (void)returncode;
}

/* idle <how> <name>: end with two idle workers called name */
static int idle(const char *how, const char *name)
{
    pthread_t t[2];
    int i;

    for (i = 0; i < 2; i++)
    {
        if (pthread_create(&t[i], NULL, idler, NULL))
        {
            printf("[XFD] idle: pthread_create failed\n");
            return 1;
        }
        pthread_setname_np(t[i], name);
    }
    while (idle_workers < 2)
        sleep_ms(10);
    __stdc_set_taskexit(not_mine);
    sleep_ms(200);
    if (strcmp(how, "exit"))
        return 0;
    pthread_mutex_lock(&idle_lock);
    idle_exit = 1;
    pthread_cond_signal(&idle_cond);
    pthread_mutex_unlock(&idle_lock);
    sleep_ms(5000);
    printf("[XFD] idle: exit() in a worker did not end the program\n");
    return 1;
}

/* take <file>: the next process; exits 0 if it gets the record lock on
   bytes 0-9 of file, 3 if another process holds it */
static int take(const char *file)
{
    struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 10 };
    int fd = open(file, O_RDWR);

    if (fd < 0)
        return 2;
    if (fcntl(fd, F_SETLK, &fl))
    {
        fl.l_type = F_WRLCK;
        if (!fcntl(fd, F_GETLK, &fl) && fl.l_type != F_UNLCK)
            printf("[XFD] take: held by process %d\n", (int)fl.l_pid);
        close(fd);
        return 3;
    }
    close(fd);
    return 0;
}

/* slave <file>: read stdin to its end, then say how it ended */
static int slave(const char *file)
{
    char buf[64], text[32];
    ssize_t n;

    signal(SIGHUP, SIG_IGN);
    while ((n = read(0, buf, sizeof(buf))) > 0)
        ;
    if (n == 0)
        snprintf(text, sizeof(text), "eof\n");
    else
        snprintf(text, sizeof(text), "error %d\n", errno);
    put_result(file, text);
    return 0;
}

/* observer <file>: stdin is a pipe the child writes "x" to, stdout one its
   worker reads. Within 10 s stdin must reach its end; then a write to
   stdout must fail. */
static int observer(const char *file)
{
    struct pollfd p = { 0, POLLIN, 0 };
    char buf[8], text[64];
    ssize_t n;

    /* the write must fail, not end this program */
    signal(SIGPIPE, SIG_IGN);
    n = read(0, buf, 1);
    if (n != 1 || buf[0] != 'x')
    {
        snprintf(text, sizeof(text), "no data (%ld)\n", (long)n);
        put_result(file, text);
        return 0;
    }
    if (poll(&p, 1, 10000) != 1)
        snprintf(text, sizeof(text), "no eof; ");
    else if ((n = read(0, buf, sizeof(buf))) != 0)
        snprintf(text, sizeof(text), "read %ld; ", (long)n);
    else
        snprintf(text, sizeof(text), "eof; ");
    n = write(1, "y", 1);
    strcat(text, n == 1 ? "reader open\n" : "reader gone\n");
    put_result(file, text);
    return 0;
}

/* --- the driver --- */

static int run_argv(char **argv, int *code)
{
    int status = 0, err;
    pid_t pid;

    err = posix_spawn(&pid, self, NULL, NULL, argv, NULL);
    if (err)
        return err;
    if (waitpid(pid, &status, 0) != pid)
        return errno;
    if (!WIFEXITED(status))
        return EIO;
    *code = WEXITSTATUS(status);
    return 0;
}

static int run_child(const char *kind, const char *how, const char *tag)
{
    char *argv[] = { self, "child", (char *)kind, (char *)how, (char *)tag, NULL };
    int code = 0, err = run_argv(argv, &code);

    return err ? err : code ? EIO : 0;
}

static void case_pipe(const char *how)
{
    char name[32], tag[32], file[64], line[64] = "";
    int err;

    snprintf(name, sizeof(name), "pipe-%s", how);
    snprintf(tag, sizeof(tag), "%d-%s", (int)getpid(), name);
    result_name(file, sizeof(file), tag);
    unlink(file);
    if ((err = run_child("pipe", how, tag)))
        FAIL(name, "child: %s", strerror(err));
    else if (!get_result(file, line, sizeof(line), 15000))
        FAIL(name, "the observer said nothing");
    else if (strcmp(line, "eof; reader gone\n"))
        FAIL(name, "the observer saw: %s", strtok(line, "\n"));
    else
        PASS(name);
}

static void case_lock(const char *how)
{
    char name[32], tag[32], file[64];
    struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 20, .l_len = 10 };
    int fd, err;

    snprintf(name, sizeof(name), "lock-%s", how);
    snprintf(tag, sizeof(tag), "%d-%s", (int)getpid(), name);
    result_name(file, sizeof(file), tag);
    if ((fd = open(file, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0 ||
        write(fd, "0123456789012345678901234567890123456789", 40) != 40)
    {
        FAIL(name, "create %s: %s", file, strerror(errno));
        return;
    }
    /* the range the worker waits for in lockwait, the lock in flock */
    if (fcntl(fd, F_SETLK, &fl))
        FAIL(name, "F_SETLK 20-29: %s", strerror(errno));
    else if (flock(fd, LOCK_EX))
        FAIL(name, "flock: %s", strerror(errno));
    else if ((err = run_child("lock", !strcmp(how, "wait") ? "lockwait" : how, tag)))
        FAIL(name, "child: %s", strerror(err));
    else
    {
        char *argv[] = { self, "take", file, NULL };
        int code = 0;

        fl.l_start = 0;
        /* lock-held: the next process asks first, as a program started
           again after the child's would */
        if (!strncmp(how, "held", 4) && ((err = run_argv(argv, &code)) || code))
        {
            if (err)
                FAIL(name, "the next process: %s", strerror(err));
            else
                FAIL(name, "the next process did not get the lock (exit %d): the child's process did not end", code);
        }
        else if (fcntl(fd, F_SETLK, &fl))
            FAIL(name, "the child's record lock is still held: F_SETLK 0-9: %s", strerror(errno));
        else
        {
            close(fd);
            fd = -1;
            if (unlink(file))
                FAIL(name, "the child's file is still open: delete: %s", strerror(errno));
            else
                PASS(name);
        }
    }
    if (fd >= 0)
    {
        fl.l_type = F_UNLCK;
        fl.l_start = 0;
        fl.l_len = 0;
        fcntl(fd, F_SETLK, &fl);
        close(fd);
    }
    unlink(file);
}

static void case_pty(const char *how)
{
    char name[32], tag[32], file[64], line[32] = "";
    int err;

    snprintf(name, sizeof(name), "pty-%s", how);
    snprintf(tag, sizeof(tag), "%d-%s", (int)getpid(), name);
    result_name(file, sizeof(file), tag);
    unlink(file);
    if ((err = run_child("pty", how, tag)))
        FAIL(name, "child: %s", strerror(err));
    else if (!get_result(file, line, sizeof(line), 8000))
        FAIL(name, "the program on the slave did not end: the master is still open");
    else if (strncmp(line, "eof", 3))
        FAIL(name, "the program on the slave ended with '%s'", strtok(line, "\n"));
    else
        PASS(name);
}

static void case_thread(const char *how)
{
    char name[32], task[32];
    char *argv[] = { self, "idle", (char *)how, task, NULL };
    int code = 0, err;
    struct Task *left;

    snprintf(name, sizeof(name), "thread-%s", how);
    snprintf(task, sizeof(task), "xfd%d-%s", (int)getpid(), how);
    if ((err = run_argv(argv, &code)) || code)
    {
        FAIL(name, "child: %s (exit %d)", err ? strerror(err) : "failed", code);
        return;
    }
    left = FindTask((CONST_STRPTR)task);
    if (left)
        FAIL(name, "a worker of the ended program remains: task %p", left);
    else
        PASS(name);
}

/* ExitFdsTest <name>: only the cases whose name contains it */
static const char *only;

static int wanted(const char *name)
{
    return !only || strstr(name, only);
}

int main(int argc, char **argv)
{
    self = argv[0];
    if (argc == 5 && !strcmp(argv[1], "child"))
    {
        setvbuf(stdout, NULL, _IOLBF, 0);
        return child(argv[2], argv[3], argv[4]);
    }
    if (argc == 3 && !strcmp(argv[1], "slave"))
        return slave(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "observer"))
        return observer(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "take"))
        return take(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "idle"))
        return idle(argv[2], argv[3]);

    setvbuf(stdout, NULL, _IOLBF, 0);
    only = argc == 2 ? argv[1] : NULL;
    if (wanted("pipe-read")) case_pipe("read");
    if (wanted("pipe-fread")) case_pipe("fread");
    if (wanted("pipe-poll")) case_pipe("poll");
    if (wanted("lock-wait")) case_lock("wait");
    if (wanted("lock-fread")) case_lock("fread");
    if (wanted("lock-flock")) case_lock("flock");
    if (wanted("lock-spin")) case_lock("spin");
    if (wanted("lock-held")) case_lock("held");
    if (wanted("lock-heldthread")) case_lock("heldthread");
    if (wanted("lock-heldlinked")) case_lock("heldlinked");
    if (wanted("pty-read")) case_pty("read");
    if (wanted("pty-fread")) case_pty("fread");
    if (wanted("thread-end")) case_thread("end");
    if (wanted("thread-exit")) case_thread("exit");
    printf("[XFD] result=%s pass=%d fail=%d\n", failed ? "FAIL" : "PASS", passed, failed);
    return failed ? 5 : 0;
}
