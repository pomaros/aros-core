/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 * The children a program started with posix_spawn(), shared by its threads. */
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <sys/wait.h>
#include <errno.h>
#include <poll.h>
#include <libraries/fd.h>

#include "__posixc_children.h"
#include "__fd_namespace.h"
#include "__fdesc.h"

struct __posixc_children *__posixc_children_get(BOOL create)
{
    struct __fd_namespace *space = __fd_namespace_current();
    struct __posixc_children *children;

    if (!space)
        return NULL;
    ObtainSemaphore(&space->guard);
    children = space->children;
    if (!children && create)
    {
        children = AllocVec(sizeof(*children), MEMF_PUBLIC | MEMF_CLEAR);
        if (children)
        {
            children->references = 1; /* the namespace's */
            InitSemaphore(&children->lock);
            NEWLIST((struct List *)&children->list);
            NEWLIST((struct List *)&children->waiters);
            space->children = children;
        }
    }
    if (children)
        __atomic_add_fetch(&children->references, 1, __ATOMIC_RELAXED);
    ReleaseSemaphore(&space->guard);
    return children;
}

void __posixc_children_drop(struct __posixc_children *children)
{
    struct __posixc_child *child;

    if (!children || __atomic_sub_fetch(&children->references, 1, __ATOMIC_ACQ_REL))
        return;
    /* No running child is left (each holds a reference): every record
       still listed is a zombie nobody waited for. */
    while ((child = (struct __posixc_child *)REMHEAD((struct List *)&children->list)))
        FreeVec(child);
    FreeVec(children);
}

void __posixc_children_release_namespace(struct __fd_namespace *space)
{
    struct __posixc_children *children = space->children;

    space->children = NULL;
    __posixc_children_drop(children);
}

void __posixc_children_add(struct __posixc_children *children,
    struct __posixc_child *child)
{
    ObtainSemaphore(&children->lock);
    ADDTAIL((struct List *)&children->list, (struct Node *)child);
    ReleaseSemaphore(&children->lock);
}

void __posixc_children_exit(struct __posixc_children *children,
    struct __posixc_child *child, int status)
{
    struct __posixc_child_waiter *waiter;

    ObtainSemaphore(&children->lock);
    child->status = status;
    child->task = NULL;
    child->exited = TRUE;
    ForeachNode(&children->waiters, waiter)
        Signal(waiter->task, waiter->mask);
    ReleaseSemaphore(&children->lock);
    __posixc_children_drop(children);
}

/* Under the lock: the first matching zombie, and whether a matching child
   is still running. */
static struct __posixc_child *find(struct __posixc_children *children,
    pid_t pid, BOOL *running)
{
    struct __posixc_child *child;

    *running = FALSE;
    ForeachNode(&children->list, child)
    {
        if (pid != -1 && child->pid != pid)
            continue;
        if (child->exited)
            return child;
        *running = TRUE;
    }
    return NULL;
}

pid_t __posixc_children_wait(pid_t pid, int *status, ULONG *also,
    BOOL block, BOOL *running)
{
    struct __posixc_children *children = __posixc_children_get(FALSE);
    struct __posixc_child_waiter waiter;
    struct __posixc_child *child;
    BYTE signal = -1;
    pid_t result = 0;

    *running = FALSE;
    if (!children)
        return 0;
    waiter.task = FindTask(NULL);
    waiter.mask = 0;
    ObtainSemaphore(&children->lock);
    child = find(children, pid, running);
    if (child)
        REMOVE(child);
    else if (*running && block)
    {
        signal = AllocSignal(-1);
        if (signal != -1)
        {
            waiter.mask = 1UL << signal;
            ADDTAIL((struct List *)&children->waiters, (struct Node *)&waiter);
        }
    }
    ReleaseSemaphore(&children->lock);

    if (child)
    {
        if (status)
            *status = child->status;
        result = child->pid;
        FreeVec(child);
    }
    else if (*running && block)
    {
        /* Without a free signal bit, poll rather than fail the wait. */
        ULONG extra = also ? *also : 0;
        ULONG received;

        if (waiter.mask)
            received = Wait(waiter.mask | extra);
        else
        {
            Delay(1);
            received = SetSignal(0, extra) & extra;
        }
        if (also)
            *also = received & extra;
        if (waiter.mask)
        {
            ObtainSemaphore(&children->lock);
            REMOVE(&waiter.node);
            ReleaseSemaphore(&children->lock);
            FreeSignal(signal);
        }
    }
    __posixc_children_drop(children);
    return result;
}

BOOL __posixc_children_signal(pid_t pid, ULONG signals)
{
    struct __posixc_children *children = __posixc_children_get(FALSE);
    struct __posixc_child *child;
    BOOL found = FALSE;

    if (!children)
        return FALSE;
    ObtainSemaphore(&children->lock);
    ForeachNode(&children->list, child)
    {
        if (child->pid != pid)
            continue;
        found = TRUE;
        /* The child cannot finish exiting while we hold the lock. */
        if (!child->exited && signals)
            Signal(child->task, signals);
        break;
    }
    ReleaseSemaphore(&children->lock);
    __posixc_children_drop(children);
    return found;
}

BOOL __posixc_children_listed(struct __posixc_children *children, pid_t pid)
{
    struct __posixc_child *child;
    BOOL found = FALSE;

    ObtainSemaphore(&children->lock);
    ForeachNode(&children->list, child)
        if (child->pid == pid)
        {
            found = TRUE;
            break;
        }
    ReleaseSemaphore(&children->lock);
    return found;
}

static void pidfd_disarm(struct fd_poll_arm *arm)
{
    struct __posixc_child_waiter *waiter = arm->fpa_Private[0];
    struct __posixc_children *children = arm->fpa_Private[1];

    ObtainSemaphore(&children->lock);
    REMOVE(&waiter->node);
    ReleaseSemaphore(&children->lock);
    FreeVec(waiter);
}

UWORD __posixc_children_poll(struct __posixc_children *children, pid_t pid,
    struct fd_poll_arm *arm)
{
    struct __posixc_child_waiter *waiter = NULL;
    struct __posixc_child *child;
    UWORD state = POLLIN | POLLHUP; /* reaped: no record left */

    if (arm)
    {
        waiter = AllocVec(sizeof(*waiter), MEMF_PUBLIC | MEMF_CLEAR);
        if (!waiter)
        {
            arm->fpa_Error = ENOMEM;
            return 0;
        }
        waiter->task = arm->fpa_Task;
        waiter->mask = arm->fpa_Signals;
    }
    ObtainSemaphore(&children->lock);
    ForeachNode(&children->list, child)
        if (child->pid == pid)
        {
            state = child->exited ? POLLIN : 0;
            break;
        }
    /* Armed before the lock is left: an exit after this scan signals. */
    if (waiter)
        ADDTAIL((struct List *)&children->waiters, (struct Node *)waiter);
    ReleaseSemaphore(&children->lock);
    if (waiter)
    {
        arm->fpa_Private[0] = waiter;
        arm->fpa_Private[1] = children;
        arm->fpa_Disarm = pidfd_disarm;
    }
    return state;
}
