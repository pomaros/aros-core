/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1. */
#ifndef POSIXC_CHILDREN_H
#define POSIXC_CHILDREN_H
#include <exec/types.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <sys/types.h>

/* The children a program started with posix_spawn(). One list per program:
 * it hangs off the descriptor namespace, which a Process shares with its
 * pthread workers, so any thread of the program can wait for or signal a
 * child another thread started. Each running child holds a reference, so
 * the list outlives a parent that exits first.
 *
 * A record is published by the parent once the child has prepared its
 * program, and stays listed until waitpid() reaps it. The child marks it
 * exited as its last access, under the lock; until then record->task is
 * valid for anyone holding the lock. */
struct __posixc_child {
    struct MinNode node;
    pid_t pid;
    struct Task *task;
    BOOL exited;
    int status; /* the program's wait status, valid once exited */
};

struct __posixc_children {
    ULONG references;
    struct SignalSemaphore lock;
    struct MinList list;    /* struct __posixc_child */
    struct MinList waiters; /* struct __posixc_child_waiter */
};

struct __posixc_child_waiter {
    struct MinNode node;
    struct Task *task;
    ULONG mask;
};

struct __fd_namespace;

/* The current program's list, retained; created on demand when create. */
struct __posixc_children *__posixc_children_get(BOOL create);
void __posixc_children_drop(struct __posixc_children *children);
/* Called once when the descriptor namespace holding the list goes away. */
void __posixc_children_release_namespace(struct __fd_namespace *space);

/* Parent: publish a child whose program is about to run. */
void __posixc_children_add(struct __posixc_children *children,
    struct __posixc_child *child);
/* Child Task, as its last use of the record: store the wait status, wake
 * the waiters, then drop the child's reference to the list. Uses Exec only,
 * so it may run after the child closed its own C library bases. */
void __posixc_children_exit(struct __posixc_children *children,
    struct __posixc_child *child, int status);

/* waitpid() for spawned children, one pass. Returns the pid reaped, else 0;
 * *running tells whether a matching child is still running. With block, a
 * pass that finds only running children waits once for any child to exit
 * or for a signal in *also, then returns 0 for the caller to look again;
 * *also is then the signals of the wait that came among them. */
pid_t __posixc_children_wait(pid_t pid, int *status, ULONG *also,
    BOOL block, BOOL *running);
/* kill() for spawned children: TRUE when pid is one of them (signalled when
 * still running, a zombie otherwise). */
BOOL __posixc_children_signal(pid_t pid, ULONG signals);

/* pidfd_open(): a descriptor that watches one spawned child. It holds a
 * reference to the list, so it outlives the program's own. */
struct __fcb_pidfd {
    struct __posixc_children *children;
    pid_t pid;
};
/* TRUE when pid is a child in the list, running or a zombie. */
BOOL __posixc_children_listed(struct __posixc_children *children, pid_t pid);
/* poll() provider of a pidfd: POLLIN once the child has exited (a
 * waitpid(WNOHANG) would succeed), POLLIN | POLLHUP once it was reaped.
 * With arm, the armed task is signalled when any child exits. */
struct fd_poll_arm;
UWORD __posixc_children_poll(struct __posixc_children *children, pid_t pid,
    struct fd_poll_arm *arm);

/* The wait status of a program that returned code: WIFEXITED is true and
 * WEXITSTATUS gives the low eight bits, as POSIX exit statuses have. */
static inline int __posixc_exit_status(LONG code)
{
    return (int)((code & 0xff) << 8);
}
#endif
