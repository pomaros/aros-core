/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX signals between processes: kill(), the actions of sigaction(),
    the masks of sigprocmask() and their delivery. See __posixc_signal.c.
*/
#ifndef __POSIXC_SIGNAL_H
#define __POSIXC_SIGNAL_H

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <signal.h>

/* The Exec signal that wakes a thread for a POSIX signal: the break signal,
   which every blocking wait of posixc and pthread includes, which the socket
   library ends its own waits on, and which a plain AmigaDOS command reacts
   to. A break that no kill() explains, received by the program's task, is a
   SIGINT (a CTRL-C typed in its Shell). */
#define __POSIXC_SIGWAKE SIGBREAKF_CTRL_C

/* __posixc_sig_deliver() results */
#define __POSIXC_SIG_HANDLED  1 /* a handler ran */
#define __POSIXC_SIG_NORESTART 2 /* one of them without SA_RESTART */

struct __posixc_sigproc;
struct __fd_namespace;
struct PosixCIntBase;

/* One thread of a process, kept in its posixc base. */
struct __posixc_sigthread
{
    struct MinNode node;            /* in the process's list of threads */
    struct Task *task;
    struct __posixc_sigproc *proc;  /* NULL: not part of a process */
    UQUAD pending;                  /* signals sent to this thread (raise()) */
    ULONG seen;                     /* the process's post count last taken */
    BOOL foreign;                   /* took a break that is no POSIX signal */
    int threadexitcode;             /* own exit() code, RETURN_FAIL for other stops */
    void (*threadexit)(int);        /* how this thread ends, if it said so */
};

/* Open and close hooks of a posixc base (after its descriptor namespace). */
int __posixc_sig_open(struct PosixCIntBase *base);
void __posixc_sig_close(struct PosixCIntBase *base);
/* The namespace that holds the process record goes away. */
void __posixc_sig_release_namespace(struct __fd_namespace *space);

/* kill(): 0, or an errno value (ESRCH when pid names no process). */
int __posixc_sig_kill(pid_t pid, int sig);

/* After a Wait() that included __POSIXC_SIGWAKE (received: what it
   returned): whether the calling thread has a signal to deliver or must
   end. A break no kill() explains becomes a SIGINT here. The caller then
   releases every resource the interrupted call holds (I/O requests, locks,
   signal bits, retained descriptors) and calls __posixc_sig_deliver(). */
BOOL __posixc_sig_ready(ULONG received);
/* Deliver what is pending for the calling thread: handlers run here. Does
   not return when the default action ends the process or the thread ends.
   Returns __POSIXC_SIG_* flags. Must be called with nothing held. */
int __posixc_sig_deliver(void);
/* Whether the calling thread belongs to a process that takes signals. */
BOOL __posixc_sig_member(void);
int __posixc_sig_raise(int sig);
/* At the end of a call that waited: a break the wait took that was no
   POSIX signal (pthread_cancel(), a CheckSignal() user) is given back. */
void __posixc_sig_settle(void);
/* Whether the calling thread has a signal to deliver now (a cheap check,
   for the entry of calls that do not wait). */
BOOL __posixc_sig_due(void);
/* A call of another library (a socket) failed with EINTR, having ended on
   the wake signal (and maybe set it again, as bsdsocket does: it is taken
   here): deliver, and tell whether the call is to be restarted (no
   handler without SA_RESTART ran). FALSE outside a process. */
BOOL __posixc_sig_restart(void);
/* Wait() for signals or a POSIX signal: returns the received ones among
   signals; *ready tells whether __posixc_sig_deliver() has work. */
ULONG __posixc_sig_wait(ULONG signals, BOOL *ready);

/* The wait status a process that ended by a signal left in its task's
   ETask (et_Result2); FALSE when it ended otherwise. take also frees it
   (the task's own note). */
BOOL __posixc_sig_exitstatus(struct ETask *et, int *status, BOOL take);

/* sigaction(), signal(), sigprocmask(), sigpending() for the calling
   thread's process. */
int __posixc_sig_action(int sig, const struct sigaction *act, struct sigaction *oldact);
int __posixc_sig_mask(int how, const sigset_t *set, sigset_t *oldset);
int __posixc_sig_pending(sigset_t *set);
/* The calling thread's process id: the task that started its program. */
pid_t __posixc_sig_pid(void);

#endif /* __POSIXC_SIGNAL_H */
