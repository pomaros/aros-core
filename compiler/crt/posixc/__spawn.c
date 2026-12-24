/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 *
 * posix_spawn() and posix_spawnp(): the child is a new DOS Process running
 * spawn_launcher(). It opens its own C library instance, which copies the
 * caller's descriptor table as a vfork() child does, applies the file
 * actions and attributes to that copy, and prepares the program (search,
 * permission, format, arguments, environment). Only then does it report to
 * the caller, with the error of any failed step, so an exec failure is the
 * return value of posix_spawn(). The caller waits for that report and
 * nothing else: its own Task state, stack and descriptors are never
 * borrowed, so any thread may spawn, several at once.
 *
 * The program is loaded after the report. AROS reads and relocates a whole
 * program before it runs, about a second for one of a hundred megabytes,
 * and a caller that draws a window must not stand still for that. A program
 * that turns out not to load then ends as POSIX provides: the child exits
 * with status 127, with the reason on its standard error. */

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/stdc.h>
#include <exec/exec.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <libraries/stdc.h>
#include <aros/startup.h>

#include <setjmp.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"
#include "__exec.h"
#include "__fdesc.h"
#include "__posixc_children.h"
#include "__posixc_signal.h"
#include "__spawn.h"
#include "__tty.h"

/* Lives on the caller's stack until the child has reported. */
struct spawn_request {
    struct Task *parent;
    ULONG parent_mask;
    const char *path;
    int search;
    char *const *argv;
    char *const *envp;
    const posix_spawn_file_actions_t *actions;
    const posix_spawnattr_t *attr;
    BOOL unix_paths;
    int doupath;
    struct __posixc_children *children;
    struct __posixc_child *child;
    BPTR command_path; /* the Shell path for a child of a thread */
    int done;
    int error;
};

/* A spawned program gets at least this much stack, whatever the stack of
   the thread that started it. */
#define SPAWN_MIN_STACK (1024 * 1024)

static struct PosixCIntBase *open_bases(void)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)OpenLibrary((STRPTR)"posixc.library", 0);

    if (!PosixCBase)
        return NULL;
    /* As the vfork() launcher: own stdc/stdcio bases for this Task, and a
       malloc pool of its own for the program run here. */
    PosixCBase->PosixCBase.StdCBase =
        (struct StdCBase *)OpenLibrary((STRPTR)"stdc.library", 0);
    PosixCBase->PosixCBase.StdCIOBase =
        (struct StdCIOBase *)OpenLibrary((STRPTR)"stdcio.library", 0);
    if (!PosixCBase->PosixCBase.StdCBase || !PosixCBase->PosixCBase.StdCIOBase)
    {
        if (PosixCBase->PosixCBase.StdCIOBase)
            CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
        if (PosixCBase->PosixCBase.StdCBase)
            CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
        CloseLibrary((struct Library *)PosixCBase);
        return NULL;
    }
    __posixc_inherit_mempool(PosixCBase->PosixCBase.StdCBase, 0);
    return PosixCBase;
}

/* The launcher Process runs on the caller's standard streams: CreateNewProc()
   gives them to it and __exec_do() puts them back after the program. They
   are borrowed. The caller keeps them open only until the report; then it
   may close them, or they are handles of descriptors this Task copied from
   the caller, and closing the posixc instance below closes them when it
   drops the last reference. A Process stream must name a live handle: the
   stdcio close hook writes the saved buffering mode back into the handle it
   finds in pr_CIS and pr_COS, and so wrote into freed memory that another
   Task's DOS packet had reused. So the launcher lets go of its streams
   before it closes its bases. */
static void close_bases(struct PosixCIntBase *PosixCBase)
{
    struct Process *me = (struct Process *)FindTask(NULL);

    SelectInput(BNULL);
    SelectOutput(BNULL);
    me->pr_CES = BNULL;

    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
    CloseLibrary((struct Library *)PosixCBase);
}

/* In the child, on its own descriptor table and directory. */
static int apply_actions(const posix_spawn_file_actions_t *actions)
{
    const struct __posix_spawn_action *action;
    int fd, flags, error;

    for (action = actions ? actions->__head : NULL; action; action = action->next)
    {
        switch (action->kind)
        {
        case __SPAWN_CLOSE:
            /* POSIX.1-2024: closing a descriptor that is not open is fine. */
            if (close(action->fd) == -1 && errno != EBADF)
                return errno;
            break;

        case __SPAWN_DUP2:
            if (action->source == action->fd)
            {
                flags = fcntl(action->fd, F_GETFD);
                if (flags == -1 ||
                    fcntl(action->fd, F_SETFD, flags & ~FD_CLOEXEC) == -1)
                    return errno;
            }
            else if (dup2(action->source, action->fd) == -1)
                return errno;
            break;

        case __SPAWN_OPEN:
            fd = open(action->path, action->oflag, action->mode);
            if (fd == -1)
                return errno;
            if (fd != action->fd)
            {
                error = dup2(fd, action->fd) == -1 ? errno : 0;
                close(fd);
                if (error)
                    return error;
            }
            break;

        case __SPAWN_CHDIR:
            if (chdir(action->path) == -1)
                return errno;
            break;

        case __SPAWN_FCHDIR:
            if (fchdir(action->fd) == -1)
                return errno;
            break;

        default:
            return EINVAL;
        }
    }
    return 0;
}

static void report(struct spawn_request *request, int error)
{
    struct Task *parent = request->parent;
    ULONG mask = request->parent_mask;

    request->error = error;
    __atomic_store_n(&request->done, 1, __ATOMIC_RELEASE);
    /* The request may be gone once the parent has seen done. */
    Signal(parent, mask);
}

/* The caller has its answer already: the child's standard error, where the
   program itself would have complained, is where this can still be read. */
static void report_unloadable(const char *program, int error)
{
    char text[256];
    int length = snprintf(text, sizeof(text), "%s: cannot be loaded: %s\n",
                          program, strerror(error));

    if (length >= (int)sizeof(text))
    {
        length = sizeof(text) - 1;
        text[length - 1] = '\n';
    }
    if (length > 0)
        write(STDERR_FILENO, text, length);
}

static LONG spawn_launcher(void)
{
    struct Task *self = FindTask(NULL);
    struct spawn_request *request = self->tc_UserData;
    struct __posixc_children *children = request->children;
    struct __posixc_child *child = request->child;
    struct PosixCIntBase *PosixCBase;
    const posix_spawnattr_t *attr = request->attr;
    jmp_buf exitjmp;
    volatile int exec_error = 0; /* written by the program's exit */
    int error;
    APTR exec_id = NULL;
    LONG ret;
    int status;
    char program[108];

    /* A child of a thread gets the program's Shell path. It takes the
       caller's copy before reporting; until then the caller owns it. */
    if (request->command_path)
    {
        struct CommandLineInterface *cli = Cli();

        if (cli)
        {
            BPTR old = cli->cli_CommandDir;

            cli->cli_CommandDir = request->command_path;
            request->command_path = BNULL;
            __exec_free_path(old);
        }
    }

    PosixCBase = open_bases();
    if (!PosixCBase)
    {
        report(request, ENOMEM);
        return -1;
    }

    /* Paths given by the caller obey its conversion mode. */
    __cwd_runtime_conversion_set(request->unix_paths);
    PosixCBase->doupath = request->doupath;

    if (attr && (attr->__flags & POSIX_SPAWN_SETSIGMASK))
        PosixCBase->sigmask = attr->__sigmask;
    if (attr && (attr->__flags & POSIX_SPAWN_RESETIDS))
    {
        PosixCBase->euid = PosixCBase->uid;
        PosixCBase->egid = PosixCBase->gid;
    }
    /* POSIX_SPAWN_SETSIGDEF needs nothing: the program's C library instance
       starts with every signal at its default action. */

    error = apply_actions(request->actions);
    /* POSIX_SPAWN_SETSID: a new session whose controlling terminal is the
       one on descriptor 0, as setsid() then TIOCSCTTY in a forked child.
       Without a terminal there, no console. */
    if (!error && attr && (attr->__flags & POSIX_SPAWN_SETSID))
        __tty_attach(0, TRUE);
    if (!error)
    {
        __close_on_exec_fdescs();
        errno = 0;
        exec_id = __exec_prepare_later(request->path, request->search,
                                       request->argv, request->envp);
        if (!exec_id)
            error = errno ? errno : ENOEXEC;
    }
    PosixCBase->doupath = 0;

    if (error)
    {
        report(request, error);
        close_bases(PosixCBase);
        return -1;
    }

    child->pid = (pid_t)GetETaskID(self);
    child->task = self;
    /* __exec_load() lets go of the name when it fails. */
    strlcpy(program, FilePart(request->path), sizeof(program));
    report(request, 0);

    error = __exec_load(exec_id);
    if (error)
    {
        report_unloadable(program, error);
        close_bases(PosixCBase);
        __posixc_children_exit(children, child, __posixc_exit_status(127));
        return 127;
    }

    if (setjmp(exitjmp) == 0)
    {
        __stdc_program_startup(exitjmp, (int *)&exec_error);
        __exec_do(exec_id);
        /* not reached: the program's exit jumps back to exitjmp */
    }
    ret = exec_error;
    /* A program a signal ended left its wait status in this Task. */
    if (!__posixc_sig_exitstatus(GetETask(self), &status, TRUE))
        status = __posixc_exit_status(ret);

    /* Close this Task's descriptors before the exit is published, so a
       parent that waited sees end of file on pipes the child held. */
    close_bases(PosixCBase);
    __posixc_children_exit(children, child, status);
    return ret;
}

int __posix_spawn(pid_t *pid, const char *path, int search,
    const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr,
    char *const argv[], char *const envp[])
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();
    struct Task *self = FindTask(NULL);
    struct CommandLineInterface *cli;
    struct spawn_request request;
    struct __cwd_snapshot paths;
    struct Task *process;
    BPTR cwd = BNULL, home = BNULL;
    char *found = NULL;
    IPTR stack;
    BYTE signal;
    int saved_errno = errno, old_flags, error = 0;
    pid_t child_pid;

    if (!path || !argv)
        return EINVAL;
    if (!*path)
        return ENOENT;
    if (attr && (attr->__flags & ~__SPAWN_HONOURED))
        return (attr->__flags & ~__SPAWN_KNOWN) ? EINVAL : ENOTSUP;
    /* DOS streams, CLI and RunCommand state belong to a Process. */
    if (self->tc_Node.ln_Type != NT_PROCESS || !GetETaskID(self))
        return ENOSYS;

    /* posix_spawnp() searches here, before any file action: a relative
       PATH entry means the caller's directory, as in POSIX. The child gets
       the full name. */
    if (search && !strpbrk(path, "/:"))
    {
        error = __exec_search(path, &found);
        errno = saved_errno;
        /* The user shell has no file: the launcher runs it by name */
        if (error == ENOENT && __exec_user_shell(path))
            error = 0;
        else if (error)
            return error;
        else
            path = found;
    }

    memset(&request, 0, sizeof(request));
    request.parent = self;
    request.path = path;
    request.search = 0;
    request.argv = argv;
    request.envp = envp;
    request.actions = actions;
    request.attr = attr;
    request.doupath = PosixCBase->doupath;

    /* The child's reference to the program's list of children. */
    request.children = __posixc_children_get(TRUE);
    request.child = AllocVec(sizeof(struct __posixc_child), MEMF_PUBLIC | MEMF_CLEAR);
    if (!request.children || !request.child)
    {
        error = ENOMEM;
        goto fail;
    }

    /* The caller's logical directories, which can differ from its Process
       fields (on workers in particular). The locks go to the child. */
    if (!__cwd_runtime_snapshot(&paths))
    {
        error = ENOMEM;
        goto fail;
    }
    request.unix_paths = paths.unix_paths;
    cwd = DupLock(__cwd_directory_lock(paths.cwd));
    home = DupLock(__cwd_directory_lock(paths.progdir));
    __cwd_snapshot_release(&paths);
    if (!cwd || !home)
    {
        error = ENOMEM;
        goto fail;
    }

    stack = (IPTR)self->tc_SPUpper - (IPTR)self->tc_SPLower;
    cli = Cli();
    /* A thread has no Shell of its own: the child gets the program's path,
       as a child of the program's Process would. Not NP_Path: on failure,
       CreateNewProc() frees that list only if it failed after creating the
       CLI, which the caller cannot tell. */
    if (!cli)
        request.command_path = __exec_program_path();
    if (cli && cli->cli_DefaultStack * CLI_DEFAULTSTACK_UNIT > stack)
        stack = cli->cli_DefaultStack * CLI_DEFAULTSTACK_UNIT;
    if (stack < SPAWN_MIN_STACK)
        stack = SPAWN_MIN_STACK;

    signal = AllocSignal(-1);
    if (signal == -1)
    {
        error = EAGAIN;
        goto fail;
    }
    request.parent_mask = 1UL << signal;

    {
        struct TagItem tags[] =
        {
            { NP_Entry,         (IPTR)spawn_launcher },
            { NP_StackSize,     stack },
            { NP_Input,         (IPTR)Input() },
            { NP_Output,        (IPTR)Output() },
            { NP_Error,         (IPTR)((struct Process *)self)->pr_CES },
            { NP_CloseInput,    FALSE },
            { NP_CloseOutput,   FALSE },
            { NP_CloseError,    FALSE },
            { NP_Cli,           TRUE },
            { NP_CurrentDir,    (IPTR)cwd },
            { NP_HomeDir,       (IPTR)home },
            { NP_Name,          (IPTR)"posix_spawn()" },
            { NP_UserData,      (IPTR)&request },
            /* waitpid() finds the child in the program's list, from any
               thread; no Exec death message is left behind. */
            { NP_NotifyOnDeath, FALSE },
            { TAG_DONE,         0 }
        };

        /* The child's C library copies this base's descriptors, umask,
           credentials and signal mask while it opens. Each thread has its
           own base, so concurrent spawns do not share this flag. */
        old_flags = PosixCBase->flags;
        PosixCBase->flags |= VFORK_PARENT;
        process = (struct Task *)CreateNewProc(tags);
        if (process)
        {
            cwd = home = BNULL; /* the child owns them now */
            while (!__atomic_load_n(&request.done, __ATOMIC_ACQUIRE))
                Wait(request.parent_mask);
        }
        PosixCBase->flags = old_flags;
    }
    FreeSignal(signal);

    if (!process)
    {
        error = EAGAIN;
        goto fail;
    }
    if (request.error)
    {
        /* The child exits by itself and never touches the record. */
        error = request.error;
        goto fail;
    }

    /* Read before publishing: any thread may reap the record from then on. */
    child_pid = request.child->pid;
    __posixc_children_add(request.children, request.child);
    if (pid)
        *pid = child_pid;
    FreeVec(found);
    __exec_free_path(request.command_path); /* only if the child had no CLI */
    errno = saved_errno;
    return 0;

fail:
    FreeVec(found);
    if (cwd)
        UnLock(cwd);
    if (home)
        UnLock(home);
    FreeVec(request.child);
    __posixc_children_drop(request.children);
    __exec_free_path(request.command_path);
    errno = saved_errno;
    return error;
}
