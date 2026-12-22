/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX signals between processes.

    A process is a descriptor namespace (__fd_namespace.h): the program's
    task and the pthread workers admitted into it. Its record holds the
    signals sent to the process, one action per signal (sigaction(),
    signal()) and the list of its threads; each thread keeps its mask in
    its own posixc base (sigprocmask()) and the signals sent to it alone
    (raise()). Every record is listed by process id in this library, so
    kill() reaches any process it can name, its own included.

    kill() sets the bit and sends the wake signal (__POSIXC_SIGWAKE, the
    break signal) to every thread of the process. Signals are delivered at
    delivery points only, in the thread itself: every blocking wait of
    posixc and pthread includes the wake signal, and the wait first lets go
    of what it holds (I/O requests, retained descriptors, signal bits,
    waiter nodes) before it delivers; read() and write() deliver on entry
    too. Exec task exceptions are not used: they interrupt the thread
    anywhere, inside a library call or holding its locks, and aarch64-native
    calls tc_ExceptCode in kernel mode; so a thread that never reaches a
    delivery point (a compute loop, a wait
    in another library) takes its signal when it next gets to one. The end
    of the program is one (stdc's program end calls the provider's
    sp_Deliver before the exit functions): a program whose wait in another
    library took the wake, and that then returns from main() or calls
    exit(), dies of a pending SIGTERM instead of exiting normally. The
    return of a bsdsocket call is another: a call that ended on the wake
    (EINTR) gives it back and hands it here (sp_Interrupted), so the
    handler runs, or the process ends, at the interruption itself.

    A handler runs in a thread that does not block its signal, with the
    action's mask added; a blocking call it interrupted returns EINTR unless
    the action has SA_RESTART and the call restarts (read, write, waitpid).

    The default action of most signals ends the process: the thread that
    takes it marks the process as ending and wakes the others. The
    program's task leaves through the program's exit (no atexit functions)
    with RETURN_FAIL, after leaving the wait status in its ETask's
    et_Result2 (struct exitnote) for waitpid() and the posix_spawn()
    launcher; any other thread ends through the threading library's
    function (pthread_exit()), at its next delivery point. The image is
    unloaded only after the program's exit has waited for the threads
    (pthread's exit function), so no thread runs in an unloaded image.
    exit() in a thread asks the program's task to exit the same way, and
    the end of the program stops the remaining threads.

    No job control: SIGSTOP, SIGTSTP, SIGTTIN and SIGTTOU are ignored by
    default, and SIGSTOP cannot be caught.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/stdc.h>
#include <dos/dosextens.h>
#include <dos/tty.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <aros/symbolsets.h>
#include <aros/crt_signals.h>

#include <errno.h>
#include <signal.h>
#include <string.h>

#include LC_LIBDEFS_FILE

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"
#include "__fd_namespace.h"
#include "__posixc_signal.h"

#define BIT(sig) (1ULL << ((sig) - 1))
#define ALLSIGS (_SIGMAX >= 64 ? ~0ULL : (1ULL << _SIGMAX) - 1)

#define DYING_EXIT   1  /* exit() or the end of the program */
#define DYING_SIGNAL 2  /* the default action of a signal */

struct action
{
    __sighandler_t *handler;            /* SIG_DFL, SIG_IGN or the handler */
    void (*info)(int, siginfo_t *, void *); /* with SA_SIGINFO */
    UQUAD mask;
    int flags;
};

struct __posixc_sigproc
{
    struct MinNode node;        /* in the registry */
    ULONG refs;
    pid_t pid;
    struct Task *main;          /* the task that started the program */
    BOOL listed;
    struct SignalSemaphore lock;
    UQUAD pending;              /* sent to the process */
    ULONG posted;               /* wake signals sent, for break detection */
    struct MinList threads;     /* struct __posixc_sigthread */
    struct action actions[_SIGMAX];
    pid_t sender[_SIGMAX];      /* of the pending instance */
    int dying;
    int termsig;
    int exitnormal, exitcode;
    BOOL main_exiting;          /* the program's task is in its exit */
    BOOL tty_ask;               /* a break came that the terminal may explain */
    void (*threadexit)(int);
};

/* The wait status of a process ended by a signal, in its task's ETask. */
#define EXITNOTE_MAGIC 0x50585347 /* 'PXSG' */
struct exitnote
{
    ULONG magic;
    int status;
};

static struct SignalSemaphore registry_lock;
static struct MinList registry;

/* --- records --- */

static void proc_retain(struct __posixc_sigproc *proc)
{
    __atomic_add_fetch(&proc->refs, 1, __ATOMIC_RELAXED);
}

static void proc_drop(struct __posixc_sigproc *proc)
{
    if (proc && !__atomic_sub_fetch(&proc->refs, 1, __ATOMIC_ACQ_REL))
        FreeVec(proc);
}

/* The newest listed record of pid, retained. */
static struct __posixc_sigproc *proc_find(pid_t pid)
{
    struct __posixc_sigproc *proc, *found = NULL;

    ObtainSemaphoreShared(&registry_lock);
    ForeachNode(&registry, proc)
        if (proc->pid == pid)
        {
            found = proc;
            proc_retain(found);
            break;
        }
    ReleaseSemaphore(&registry_lock);
    return found;
}

static BOOL default_ignored(int sig)
{
    switch (sig)
    {
    case SIGCHLD:
    case SIGURG:
    case SIGCONT:
#ifdef SIGWINCH
    case SIGWINCH:
#endif
    /* no job control */
    case SIGSTOP:
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU:
        return TRUE;
    }
    return FALSE;
}

/* Under proc->lock: whether sig would be dropped on arrival. */
static BOOL discarded(struct __posixc_sigproc *proc, int sig)
{
    __sighandler_t *h = proc->actions[sig - 1].handler;

    if (sig == SIGKILL)
        return FALSE;
    return h == SIG_IGN || (h == SIG_DFL && default_ignored(sig));
}

/* A sigset_t holds signal n at bit n (sigaddset()); a UQUAD here holds it
   at bit n - 1 (BIT()). */
static UQUAD mask_bits(const sigset_t *set)
{
    UQUAD bits = 0;
    int sig;

    for (sig = 1; sig <= _SIGMAX; sig++)
        if (set->__val[sig >> 5] & (1U << (sig & 0x1f)))
            bits |= BIT(sig);
    return bits;
}

static void bits_to_set(UQUAD bits, sigset_t *set)
{
    int sig;

    memset(set, 0, sizeof(*set));
    for (sig = 1; sig <= _SIGMAX; sig++)
        if (bits & BIT(sig))
            set->__val[sig >> 5] |= 1U << (sig & 0x1f);
}

static UQUAD blocked(struct PosixCIntBase *base)
{
    return mask_bits(&base->sigmask) & ~(BIT(SIGKILL) | BIT(SIGSTOP));
}

/* Under proc->lock: wake every thread but me. */
static void wake_all(struct __posixc_sigproc *proc, struct Task *me)
{
    struct __posixc_sigthread *thr;

    proc->posted++;
    ForeachNode(&proc->threads, thr)
        if (thr->task != me)
            Signal(thr->task, __POSIXC_SIGWAKE);
}

/* Send sig to the process (thr NULL) or to one of its threads. */
static void post(struct __posixc_sigproc *proc, struct __posixc_sigthread *thr,
    int sig, pid_t from)
{
    ObtainSemaphore(&proc->lock);
    if (!discarded(proc, sig))
    {
        proc->sender[sig - 1] = from;
        if (thr)
            thr->pending |= BIT(sig);
        else
        {
            proc->pending |= BIT(sig);
            /* Sent as a wake, not a break: the post count tells them apart.
               A thread of the process that sends to it delivers itself. */
            wake_all(proc, FindTask(NULL));
        }
    }
    ReleaseSemaphore(&proc->lock);
}

/* The calling thread: its base, record and process. */
static struct __posixc_sigthread *self(struct PosixCIntBase **pbase)
{
    struct PosixCIntBase *base = __cwd_runtime_base();

    if (pbase)
        *pbase = base;
    if (!base || !base->sigthread.proc || base->sigthread.task != FindTask(NULL))
        return NULL;
    return &base->sigthread;
}

/* --- the process's lifetime --- */

int __posixc_sig_open(struct PosixCIntBase *base)
{
    struct __fd_namespace *space = base->fd_namespace;
    struct __posixc_sigthread *thr = &base->sigthread;
    struct __posixc_sigproc *proc, *created = NULL, *previous;
    struct Task *me = FindTask(NULL);
    int i;

    memset(thr, 0, sizeof(*thr));
    thr->task = me;
    thr->threadexitcode = RETURN_FAIL;
    if (!space)
        return TRUE;

    ObtainSemaphore(&space->guard);
    proc = space->sigproc;
    if (!proc)
    {
        proc = AllocVec(sizeof(*proc), MEMF_PUBLIC | MEMF_CLEAR);
        if (!proc)
        {
            ReleaseSemaphore(&space->guard);
            return FALSE;
        }
        proc->refs = 1; /* the namespace's */
        proc->pid = (pid_t)space->process_id;
        proc->main = me;
        InitSemaphore(&proc->lock);
        NEWLIST((struct List *)&proc->threads);
        for (i = 0; i < _SIGMAX; i++)
            proc->actions[i].handler = SIG_DFL;
        space->sigproc = proc;
        created = proc;
    }
    ReleaseSemaphore(&space->guard);

    if (created)
    {
        /* A new program in this task: a wait status left by an earlier one
           (a Shell that ran a program a signal ended) is not its own. */
        int stale;

        __posixc_sig_exitstatus(GetETask(me), &stale, TRUE);
    }
    if (created && created->pid)
    {
        /* A program run in a task that already holds a process (the
           posix_spawn() launcher, a vfork() child, a program running
           another one) is that process after an exec: it keeps the
           signals pending for it and what it ignored. */
        ObtainSemaphore(&registry_lock);
        ForeachNode(&registry, previous)
            if (previous->pid == created->pid)
                break;
        if (previous->node.mln_Succ)
        {
            ObtainSemaphore(&previous->lock);
            created->pending = previous->pending;
            previous->pending = 0;
            for (i = 0; i < _SIGMAX; i++)
                if (previous->actions[i].handler == SIG_IGN)
                    created->actions[i].handler = SIG_IGN;
            ReleaseSemaphore(&previous->lock);
        }
        ADDHEAD((struct List *)&registry, (struct Node *)&created->node);
        created->listed = TRUE;
        ReleaseSemaphore(&registry_lock);
    }

    ObtainSemaphore(&proc->lock);
    thr->proc = proc;
    thr->seen = proc->posted;
    ADDTAIL((struct List *)&proc->threads, (struct Node *)&thr->node);
    ReleaseSemaphore(&proc->lock);
    return TRUE;
}

void __posixc_sig_close(struct PosixCIntBase *base)
{
    struct __posixc_sigthread *thr = &base->sigthread;
    struct __posixc_sigproc *proc = thr->proc;

    if (!proc)
        return;
    ObtainSemaphore(&proc->lock);
    REMOVE(&thr->node);
    thr->proc = NULL;
    ReleaseSemaphore(&proc->lock);
}

void __posixc_sig_release_namespace(struct __fd_namespace *space)
{
    struct __posixc_sigproc *proc = space->sigproc;

    if (!proc)
        return;
    space->sigproc = NULL;
    if (proc->listed)
    {
        ObtainSemaphore(&registry_lock);
        REMOVE(&proc->node);
        proc->listed = FALSE;
        ReleaseSemaphore(&registry_lock);
    }
    proc_drop(proc);
}

/* --- ending --- */

static void leave_exitnote(int status)
{
    struct ETask *et = GetETask(FindTask(NULL));
    struct exitnote *note;

    if (!et)
        return;
    note = et->et_Result2;
    if (!note)
    {
        note = AllocVec(sizeof(*note), MEMF_PUBLIC | MEMF_CLEAR);
        if (!note)
            return;
        note->magic = EXITNOTE_MAGIC;
        et->et_Result2 = note;
    }
    else if (note->magic != EXITNOTE_MAGIC)
        return; /* someone else's result */
    note->status = status;
}

BOOL __posixc_sig_exitstatus(struct ETask *et, int *status, BOOL take)
{
    struct exitnote *note = et ? et->et_Result2 : NULL;

    if (!note || note->magic != EXITNOTE_MAGIC)
        return FALSE;
    *status = note->status;
    if (take)
    {
        et->et_Result2 = NULL;
        FreeVec(note);
    }
    return TRUE;
}

/* The calling thread leaves its ending process. */
static void leave(struct __posixc_sigproc *proc, struct __posixc_sigthread *thr)
{
    void (*threadexit)(int);

    if (thr->task == proc->main)
    {
        proc->main_exiting = TRUE;
        if (__atomic_load_n(&proc->dying, __ATOMIC_ACQUIRE) == DYING_SIGNAL)
        {
            int sig = proc->termsig;

            leave_exitnote(sig & 0x7f);
            if (sig != SIGTERM && sig != SIGKILL && sig != SIGINT &&
                sig != SIGHUP && sig != SIGPIPE && sig != SIGQUIT)
                bug("[posixc] '%s' (pid %ld) ends by signal %d\n",
                    thr->task->tc_Node.ln_Name ? thr->task->tc_Node.ln_Name : "",
                    (long)proc->pid, sig);
            __stdc_jmp2exit(0, RETURN_FAIL);
        }
        __stdc_jmp2exit(proc->exitnormal, proc->exitcode);
    }
    /* Another thread: the threading library that started it ends it, which
       closes its runtime. Each copy of that library knows only its own
       threads, and a shared library the program loads (OpenGL) may bring
       one: the thread's own function comes before the process's. A task
       without one, or whose function returns, stops here, in library
       code. */
    threadexit = thr->threadexit ? thr->threadexit : proc->threadexit;
    if (threadexit)
        threadexit(thr->threadexitcode);
    for (;;)
        Wait(0);
}

/* Mark the process as ending (the first reason wins) and wake the others. */
static void ending(struct __posixc_sigproc *proc, int how, int sig,
    int normal, int code)
{
    ObtainSemaphore(&proc->lock);
    if (!proc->dying)
    {
        proc->termsig = sig;
        proc->exitnormal = normal;
        proc->exitcode = code;
        /* last: leave() reads them without the lock once it sees this */
        __atomic_store_n(&proc->dying, how, __ATOMIC_RELEASE);
    }
    wake_all(proc, FindTask(NULL));
    ReleaseSemaphore(&proc->lock);
}

/* --- delivery --- */

/* Whether the calling thread must act: leave its process, or deliver. */
static BOOL must_act(struct PosixCIntBase *base, struct __posixc_sigthread *thr)
{
    struct __posixc_sigproc *proc = thr->proc;
    UQUAD avail;

    if (__atomic_load_n(&proc->dying, __ATOMIC_ACQUIRE))
    {
        /* the program's task in its exit has nothing more to do */
        if (thr->task != proc->main || !proc->main_exiting)
            return TRUE;
    }
    /* The terminal is asked even when SIGINT is ignored or blocked: the
       break may stand for another signal. */
    if (thr->task == proc->main && __atomic_load_n(&proc->tty_ask, __ATOMIC_ACQUIRE)
        && __stdc_get_errorptr() != NULL)
        return TRUE;
    avail = (__atomic_load_n(&proc->pending, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&thr->pending, __ATOMIC_ACQUIRE)) & ~blocked(base);
    if (!avail)
        return FALSE;
    /* A launcher without its program keeps them for the program. */
    return thr->task != proc->main || __stdc_get_errorptr() != NULL;
}

BOOL __posixc_sig_ready(ULONG received)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);
    struct __posixc_sigproc *proc;

    if (!thr)
        return FALSE;
    proc = thr->proc;
    if (received & __POSIXC_SIGWAKE)
    {
        ULONG posted = __atomic_load_n(&proc->posted, __ATOMIC_ACQUIRE);

        /* A break nobody posted, to the program's task: CTRL-C, or a
           signal of its terminal, which delivery asks for. To another
           thread it is someone else's (pthread_cancel()). */
        if (posted == thr->seen)
        {
            if (thr->task == proc->main && !proc->main_exiting)
            {
                __atomic_store_n(&proc->tty_ask, TRUE, __ATOMIC_RELEASE);
                post(proc, NULL, SIGINT, 0);
            }
            else
                thr->foreign = TRUE;
        }
        thr->seen = __atomic_load_n(&proc->posted, __ATOMIC_ACQUIRE);
    }
    return must_act(base, thr);
}

/* A break that reached the program's task: a pseudo-terminal it is
   attached to (POSIX_SPAWN_SETSID, login_tty(), TIOCSCTTY) wakes it so for
   its signals (<dos/tty.h>, ACTION_TTY_TAKESIGNALS) and says which; another
   console knows none, and the break is a CTRL-C (SIGINT). Asked here, where
   the interrupted call holds nothing, so the packet has the port. */
static void tty_signals(struct __posixc_sigproc *proc)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    SIPTR mask;
    int sig;

    if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS || !me->pr_ConsoleTask)
        return;
    if (!DoPkt(me->pr_ConsoleTask, ACTION_TTY_TAKESIGNALS, 0, 0, 0, 0, 0))
        return;
    mask = IoErr();
    if (!mask)
        return;
    ObtainSemaphore(&proc->lock);
    /* the SIGINT the break was taken for, unless the terminal sent one or
       kill() did (a sender) */
    if (!(mask & (1UL << (SIGINT - 1))) && proc->sender[SIGINT - 1] == 0)
        proc->pending &= ~BIT(SIGINT);
    ReleaseSemaphore(&proc->lock);
    for (sig = 1; sig <= 32 && sig <= _SIGMAX; sig++)
        if (sig != SIGINT && (mask & (1UL << (sig - 1))))
            post(proc, NULL, sig, 0);
}

int __posixc_sig_deliver(void)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);
    struct __posixc_sigproc *proc;
    int result = 0;

    if (!thr)
        return 0;
    proc = thr->proc;
    if (thr->task == proc->main && __stdc_get_errorptr() != NULL
        && __atomic_exchange_n(&proc->tty_ask, FALSE, __ATOMIC_ACQ_REL))
        tty_signals(proc);
    for (;;)
    {
        struct action act;
        UQUAD avail, bit;
        pid_t from;
        int sig;

        if (__atomic_load_n(&proc->dying, __ATOMIC_ACQUIRE))
        {
            if (thr->task != proc->main)
                leave(proc, thr);
            if (!proc->main_exiting && __stdc_get_errorptr())
                leave(proc, thr);
            /* the program's task in its exit, or a launcher without a
               program: nothing to deliver any more */
            return result;
        }

        ObtainSemaphore(&proc->lock);
        /* The process may have started to end while this thread waited for
           the lock, by the very signal it came for. */
        if (proc->dying)
        {
            ReleaseSemaphore(&proc->lock);
            continue;
        }
        avail = (proc->pending | thr->pending) & ~blocked(base);
        if (!avail)
        {
            ReleaseSemaphore(&proc->lock);
            return result;
        }
        sig = (avail & BIT(SIGKILL)) ? SIGKILL : __builtin_ctzll(avail) + 1;
        bit = BIT(sig);
        if (thr->pending & bit)
            thr->pending &= ~bit;
        else
            proc->pending &= ~bit;
        act = proc->actions[sig - 1];
        from = proc->sender[sig - 1];
        if (sig == SIGKILL)
            act.handler = SIG_DFL;
        else if (act.handler != SIG_DFL && act.handler != SIG_IGN &&
                 (act.flags & SA_RESETHAND))
        {
            proc->actions[sig - 1].handler = SIG_DFL;
            proc->actions[sig - 1].info = NULL;
            proc->actions[sig - 1].flags = 0;
        }
        if (act.handler == SIG_DFL && !default_ignored(sig))
        {
            /* A launcher that has no program yet keeps it for the program
               it is about to run (an exec keeps pending signals). */
            if (thr->task == proc->main && !__stdc_get_errorptr())
            {
                proc->pending |= bit;
                ReleaseSemaphore(&proc->lock);
                return result;
            }
            /* Under the lock the signal was taken in: another thread it woke
               finds the signal or the end it brings, never neither. The
               program's task would return from its wait and exit by itself. */
            ending(proc, DYING_SIGNAL, sig, 0, RETURN_FAIL);
            ReleaseSemaphore(&proc->lock);
            leave(proc, thr);
        }
        ReleaseSemaphore(&proc->lock);

        if (act.handler == SIG_IGN || (act.handler == SIG_DFL && default_ignored(sig)))
            continue;

        {
            sigset_t saved = base->sigmask;
            UQUAD during = mask_bits(&saved) | act.mask;
            int saved_errno = errno;

            if (!(act.flags & SA_NODEFER))
                during |= bit;
            bits_to_set(during, &base->sigmask);
            if ((act.flags & SA_SIGINFO) && act.info)
            {
                siginfo_t info;

                memset(&info, 0, sizeof(info));
                info.si_signo = sig;
                info.si_code = SI_USER;
                info.si_pid = from;
                act.info(sig, &info, NULL);
            }
            else
                act.handler(sig);
            base->sigmask = saved;
            errno = saved_errno;
        }
        result |= __POSIXC_SIG_HANDLED;
        if (!(act.flags & SA_RESTART))
            result |= __POSIXC_SIG_NORESTART;
    }
}

BOOL __posixc_sig_member(void)
{
    return self(NULL) != NULL;
}

void __posixc_sig_settle(void)
{
    struct __posixc_sigthread *thr = self(NULL);

    if (thr && thr->foreign)
    {
        thr->foreign = FALSE;
        SetSignal(__POSIXC_SIGWAKE, __POSIXC_SIGWAKE);
    }
}

BOOL __posixc_sig_due(void)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);

    return thr && must_act(base, thr);
}

BOOL __posixc_sig_restart(void)
{
    if (!self(NULL))
        return FALSE;
    /* bsdsocket sets the break it ended on again (tsleep()): taken here,
       or the restarted call (or the next one) would end on it at once, and
       find no post for it: a SIGINT nobody sent. */
    SetSignal(0, __POSIXC_SIGWAKE);
    __posixc_sig_ready(__POSIXC_SIGWAKE);
    return !(__posixc_sig_deliver() & __POSIXC_SIG_NORESTART);
}

ULONG __posixc_sig_wait(ULONG signals, BOOL *ready)
{
    ULONG got;

    /* A signal already pending (unblocked by a temporary mask, or whose
       wake an earlier wait took) ends the wait at once. */
    *ready = __posixc_sig_ready(0);
    if (*ready)
        return 0;
    for (;;)
    {
        got = Wait(signals | __POSIXC_SIGWAKE);
        *ready = __posixc_sig_ready(got);
        if ((got & signals) || *ready)
            break;
    }
    if (signals & __POSIXC_SIGWAKE)
    {
        /* the caller sees the break itself */
        struct __posixc_sigthread *thr = self(NULL);

        if (thr)
            thr->foreign = FALSE;
    }
    else
        __posixc_sig_settle();
    return got & signals;
}

/* --- the calls --- */

pid_t __posixc_sig_pid(void)
{
    struct __posixc_sigthread *thr = self(NULL);

    return thr ? thr->proc->pid : (pid_t)GetETaskID(FindTask(NULL));
}

int __posixc_sig_kill(pid_t pid, int sig)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *me = self(&base);
    struct __posixc_sigproc *proc = proc_find(pid);

    if (!proc)
        return ESRCH;
    if (sig)
        post(proc, NULL, sig, me ? me->proc->pid : (pid_t)GetETaskID(FindTask(NULL)));
    proc_drop(proc);
    /* To its own process: delivered before kill() returns, when this
       thread does not block it. */
    if (sig && me && me->proc == proc && must_act(base, me))
        __posixc_sig_deliver();
    return 0;
}

static int raise_here(int sig)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);

    if (sig < 1 || sig > _SIGMAX)
        return EINVAL;
    if (!thr)
        return ESRCH;
    post(thr->proc, thr, sig, thr->proc->pid);
    if (must_act(base, thr))
        __posixc_sig_deliver();
    return 0;
}

/* A signal the library itself sends to the calling thread (SIGPIPE from
   write()): as raise(), without the round trip through stdc. */
int __posixc_sig_raise(int sig)
{
    return raise_here(sig);
}

int __posixc_sig_action(int sig, const struct sigaction *act, struct sigaction *oldact)
{
    struct __posixc_sigthread *thr = self(NULL);
    struct __posixc_sigproc *proc;
    struct action *a;

    if (sig < 1 || sig > _SIGMAX)
        return EINVAL;
    if (act && (sig == SIGKILL || sig == SIGSTOP))
        return EINVAL;
    if (!thr)
        return ENOSYS;
    proc = thr->proc;
    a = &proc->actions[sig - 1];

    ObtainSemaphore(&proc->lock);
    if (oldact)
    {
        memset(oldact, 0, sizeof(*oldact));
        if (a->flags & SA_SIGINFO)
            oldact->sa_sigaction = (void (*)(int, siginfo_t *, void *))a->info;
        else
            oldact->sa_handler = a->handler;
        oldact->sa_flags = a->flags;
        bits_to_set(a->mask, &oldact->sa_mask);
    }
    if (act)
    {
        a->flags = act->sa_flags;
        a->mask = mask_bits(&act->sa_mask);
        if (act->sa_flags & SA_SIGINFO)
        {
            a->info = act->sa_sigaction;
            /* never SIG_DFL or SIG_IGN: the handler is the function */
            a->handler = (__sighandler_t *)act->sa_sigaction;
        }
        else
        {
            a->handler = act->sa_handler;
            a->info = NULL;
        }
        /* Setting a signal to be ignored discards it where pending. */
        if (discarded(proc, sig))
        {
            struct __posixc_sigthread *t;

            proc->pending &= ~BIT(sig);
            ForeachNode(&proc->threads, t)
                t->pending &= ~BIT(sig);
        }
    }
    ReleaseSemaphore(&proc->lock);
    return 0;
}

int __posixc_sig_mask(int how, const sigset_t *set, sigset_t *oldset)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);
    UQUAD bits;

    if (!base)
        return EINVAL;
    if (set && how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK)
        return EINVAL;
    if (oldset)
        *oldset = base->sigmask;
    if (!set)
        return 0;
    bits = mask_bits(&base->sigmask);
    switch (how)
    {
    case SIG_BLOCK:
        bits |= mask_bits(set);
        break;
    case SIG_UNBLOCK:
        bits &= ~mask_bits(set);
        break;
    default:
        bits = mask_bits(set);
        break;
    }
    bits_to_set(bits, &base->sigmask);
    /* A signal this unblocks is delivered before the call returns. */
    if (thr && must_act(base, thr))
        __posixc_sig_deliver();
    return 0;
}

int __posixc_sig_pending(sigset_t *set)
{
    struct PosixCIntBase *base;
    struct __posixc_sigthread *thr = self(&base);
    UQUAD bits = 0;

    if (thr)
    {
        ObtainSemaphore(&thr->proc->lock);
        bits = (thr->proc->pending | thr->pending) & mask_bits(&base->sigmask);
        ReleaseSemaphore(&thr->proc->lock);
    }
    bits_to_set(bits, set);
    return 0;
}

/* --- the provider (aros/crt_signals.h) --- */

static APTR provider_current(void)
{
    return self(NULL);
}

static int provider_signal(APTR process, int sig, __sighandler_t *handler,
    __sighandler_t **old)
{
    struct sigaction act, oldact;
    int error;

    (void)process;
    memset(&act, 0, sizeof(act));
    act.sa_handler = handler;
    error = __posixc_sig_action(sig, &act, &oldact);
    if (!error)
        *old = (oldact.sa_flags & SA_SIGINFO)
            ? (__sighandler_t *)oldact.sa_sigaction : oldact.sa_handler;
    return error;
}

static int provider_raise(APTR process, int sig)
{
    (void)process;
    return raise_here(sig);
}

static void provider_exit(APTR process, int normal, int code)
{
    struct __posixc_sigthread *thr = process;

    thr->threadexitcode = code;
    ending(thr->proc, DYING_EXIT, 0, normal, code);
}

static void provider_threadexit(APTR process, void (*threadexit)(int))
{
    struct __posixc_sigthread *thr = process;

    /* Said by a thread, it is about that thread only. */
    if (thr->task != thr->proc->main)
    {
        thr->threadexit = threadexit;
        return;
    }
    ObtainSemaphore(&thr->proc->lock);
    thr->proc->threadexit = threadexit;
    ReleaseSemaphore(&thr->proc->lock);
}

/* The task that started the process starts a program in it: the base's
   opens from here on are the program's, or the libraries' it loads. A
   launcher that runs the program (posix_spawn(), vfork()) starts first,
   for the program's exit; the program's own start comes last. */
static void provider_programstart(APTR process)
{
    struct __posixc_sigthread *thr = process;
    struct PosixCIntBase *base;

    if (thr->task != thr->proc->main || self(&base) != thr)
        return;
    base->program_opens = __GM_GetBaseOpenCount(base);
    base->flags &= ~PROGRAM_ENDED;
}

/* What the libraries the program loaded opened then and still hold must
   not keep its process (__fdesc.c, __fd_program_close()). */
static void program_ended(struct __posixc_sigthread *thr)
{
    struct PosixCIntBase *base;
    ULONG opens;

    if (self(&base) != thr)
        return;
    opens = __GM_GetBaseOpenCount(base);
    base->program_held = opens > base->program_opens ? opens - base->program_opens : 0;
    base->flags |= PROGRAM_ENDED;
}

static void provider_programend(APTR process)
{
    struct __posixc_sigthread *thr = process;
    struct __posixc_sigproc *proc = thr->proc;

    if (thr->task != proc->main)
        return;
    program_ended(thr);
    proc->main_exiting = TRUE;
    ending(proc, DYING_EXIT, 0, 1, 0);
}

/* The program is about to end (stdc's program end, before the exit
   functions): what a wait of another library took the wake of is
   delivered now. Once the program's task has left (main_exiting), its exit
   path runs again and __posixc_sig_deliver() has nothing more to do. */
static void provider_deliver(APTR process)
{
    struct __posixc_sigthread *thr = process;
    struct PosixCIntBase *base;

    if (self(&base) != thr || !must_act(base, thr))
        return;
    __posixc_sig_deliver();
}

/* A call of another library (bsdsocket) returns with the wake set: taken
   here as __posixc_sig_wait() takes it, so a wake kill() posted delivers,
   a break nobody posted is the program's SIGINT, and a break that is
   someone else's (to a thread: pthread_cancel()) is set again. Taking it
   also keeps an EINTR retry loop from waking at once on the same break. */
static void provider_interrupted(APTR process)
{
    struct __posixc_sigthread *thr = process;
    ULONG got;

    if (self(NULL) != thr)
        return;
    got = SetSignal(0, __POSIXC_SIGWAKE) & __POSIXC_SIGWAKE;
    if (__posixc_sig_ready(got))
        __posixc_sig_deliver();
    __posixc_sig_settle();
}

static const struct CRTSignalProvider provider =
{
    CRT_SIGNALS_VERSION,
    provider_current,
    provider_signal,
    provider_raise,
    provider_exit,
    provider_threadexit,
    provider_programend,
    provider_deliver,
    provider_interrupted,
    provider_programstart
};

static int sig_init(LIBBASETYPEPTR base)
{
    (void)base;
    InitSemaphore(&registry_lock);
    NEWLIST((struct List *)&registry);
    return CRTSignalsSetProvider(&provider);
}

static int sig_expunge(LIBBASETYPEPTR base)
{
    (void)base;
    CRTSignalsSetProvider(NULL);
    return TRUE;
}

ADD2INITLIB(sig_init, 3);
ADD2EXPUNGELIB(sig_expunge, 3);

ADD2OPENLIB(__posixc_sig_open, 4);
ADD2CLOSELIB(__posixc_sig_close, 4);
ADD2ABORTOPENLIB(__posixc_sig_close, 4);
