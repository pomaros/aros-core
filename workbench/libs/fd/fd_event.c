/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Event counter descriptors, with the semantics of Linux eventfd(2).

    One allocation per open description (counter, non-blocking status,
    the list of armed polls and blocked callers) and one binding per
    number, as for buffer descriptors. Every state change signals the
    armed waiters under the counter's lock, so a disarm that has taken the
    lock knows no signal is still on its way.
*/

#ifndef FD_POLL_HOST_FIXTURE
#include <aros/libcall.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <proto/exec.h>
#include <proto/fd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE
#endif

#define EVENT_MAX 0xfffffffffffffffeULL

struct event_file {
    struct Library *base;
    struct SignalSemaphore lock;
    UQUAD count;
    BOOL semaphore;
    BOOL nonblock;
    struct MinList waiters;     /* struct fd_poll_arm, fpa_Events says why */
    ULONG bindings;
};

struct event_binding {
    struct event_file *file;
    LONG flags;                 /* FD_CLOEXEC */
};

/* Under the lock: wake the waiters a change to these events concerns. */
static void event_notify(struct event_file *file, UWORD events)
{
    struct MinNode *node;

    for (node = file->waiters.mlh_Head; node->mln_Succ; node = node->mln_Succ)
    {
        struct fd_poll_arm *arm = (struct fd_poll_arm *)node;

        if (arm->fpa_Events & events)
            Signal(arm->fpa_Task, arm->fpa_Signals);
    }
}

static UWORD event_state(struct event_file *file)
{
    UWORD state = 0;

    if (file->count)
        state |= FD_POLLIN;
    if (file->count < EVENT_MAX)
        state |= FD_POLLOUT;
    return state;
}

static void event_disarm(struct fd_poll_arm *arm)
{
    struct event_file *file = arm->fpa_Private[0];

    ObtainSemaphore(&file->lock);
    Remove((struct Node *)&arm->fpa_Node);
    ReleaseSemaphore(&file->lock);
}

static UWORD event_poll(APTR data, LONG fd, UWORD events, struct fd_poll_arm *arm)
{
    struct event_file *file = ((struct event_binding *)data)->file;
    UWORD state;

    (void)fd;
    (void)events;
    ObtainSemaphore(&file->lock);
    if (arm)
    {
        AddTail((struct List *)&file->waiters, (struct Node *)&arm->fpa_Node);
        arm->fpa_Private[0] = file;
        arm->fpa_Disarm = event_disarm;
    }
    state = event_state(file);
    ReleaseSemaphore(&file->lock);
    return state;
}

/*
    Under the lock, which is held again on return: sleep until a change
    that concerns events. The caller tests its condition again. EAGAIN
    when the task has no free signal.
*/
static LONG event_sleep(struct event_file *file, UWORD events)
{
    struct fd_poll_arm self;
    BYTE sigbit = AllocSignal(-1);

    if (sigbit < 0)
        return EAGAIN;
    self.fpa_Task = FindTask(NULL);
    self.fpa_Signals = 1UL << sigbit;
    self.fpa_Events = events;
    AddTail((struct List *)&file->waiters, (struct Node *)&self.fpa_Node);
    ReleaseSemaphore(&file->lock);
    Wait(self.fpa_Signals);
    ObtainSemaphore(&file->lock);
    Remove((struct Node *)&self.fpa_Node);
    SetSignal(0, self.fpa_Signals);
    FreeSignal(sigbit);
    return 0;
}

static SIPTR event_read(APTR data, LONG fd, APTR buf, IPTR nbytes, LONG *error)
{
    struct event_file *file = ((struct event_binding *)data)->file;
    UQUAD value;

    (void)fd;
    if (nbytes < sizeof(value))
    {
        *error = EINVAL;
        return -1;
    }
    ObtainSemaphore(&file->lock);
    while (file->count == 0)
    {
        if (file->nonblock)
            *error = EAGAIN;
        else
            *error = event_sleep(file, FD_POLLIN);
        if (*error)
        {
            ReleaseSemaphore(&file->lock);
            return -1;
        }
    }
    if (file->semaphore)
    {
        value = 1;
        file->count--;
    }
    else
    {
        value = file->count;
        file->count = 0;
    }
    event_notify(file, FD_POLLOUT);
    ReleaseSemaphore(&file->lock);
    CopyMem(&value, buf, sizeof(value));
    return sizeof(value);
}

static SIPTR event_write(APTR data, LONG fd, CONST_APTR buf, IPTR nbytes, LONG *error)
{
    struct event_file *file = ((struct event_binding *)data)->file;
    UQUAD value;

    (void)fd;
    if (nbytes < sizeof(value))
    {
        *error = EINVAL;
        return -1;
    }
    CopyMem((APTR)buf, &value, sizeof(value));
    if (value == ~0ULL)
    {
        *error = EINVAL;
        return -1;
    }
    ObtainSemaphore(&file->lock);
    while (value > EVENT_MAX - file->count)
    {
        if (file->nonblock)
            *error = EAGAIN;
        else
            *error = event_sleep(file, FD_POLLOUT);
        if (*error)
        {
            ReleaseSemaphore(&file->lock);
            return -1;
        }
    }
    file->count += value;
    if (value)
        event_notify(file, FD_POLLIN);
    ReleaseSemaphore(&file->lock);
    return sizeof(value);
}

static LONG event_new_binding(struct event_file *file, LONG minimum, LONG flags,
                              BOOL exact, LONG *outfd)
{
    struct Library *FDBase = file->base;
    struct event_binding *binding;
    LONG error, fd = minimum;

    if (minimum < 0)
        return EINVAL;
    /* Numbers below 3 are each process's standard streams. */
    if (!exact && minimum < 3)
        minimum = 3;
    binding = AllocVec(sizeof(*binding), MEMF_PUBLIC);
    if (!binding)
        return ENOMEM;
    binding->file = file;
    binding->flags = flags;
    ObtainSemaphore(&file->lock);
    if (file->bindings == (ULONG)~0U)
    {
        ReleaseSemaphore(&file->lock);
        FreeVec(binding);
        return EOVERFLOW;
    }
    file->bindings++;
    ReleaseSemaphore(&file->lock);
    error = exact ? FD_Reserve(fd, FD_OWNER_EVENT, binding)
                  : FD_Alloc(minimum, FD_OWNER_EVENT, binding, &fd);
    if (error)
    {
        ObtainSemaphore(&file->lock);
        file->bindings--;
        ReleaseSemaphore(&file->lock);
        FreeVec(binding);
    }
    else
        *outfd = fd;
    return error;
}

static LONG event_retired(APTR data, APTR cookie)
{
    struct event_binding *binding = data;
    struct event_file *file = binding->file;
    ULONG left;

    (void)cookie;
    FreeVec(binding);
    ObtainSemaphore(&file->lock);
    left = --file->bindings;
    ReleaseSemaphore(&file->lock);
    if (!left)
    {
        struct Library *base = file->base;
        FreeVec(file);
        CloseLibrary(base);
    }
    return 0;
}

static LONG event_close(APTR data, LONG fd, LONG *error)
{
    struct event_binding *binding = data;
    struct Library *FDBase = binding->file->base;
    LONG close_error;

    *error = FD_RetireOwner(fd, FD_OWNER_EVENT, binding, event_retired, NULL, &close_error);
    if (!*error)
        *error = close_error;
    return *error ? -1 : 0;
}

static void event_set_nonblock(struct event_file *file, BOOL nonblock)
{
    ObtainSemaphore(&file->lock);
    file->nonblock = nonblock;
    ReleaseSemaphore(&file->lock);
}

static LONG event_ioctl(APTR data, LONG fd, IPTR request, APTR arg, LONG *error)
{
    struct event_file *file = ((struct event_binding *)data)->file;
    LONG result = 0;

    (void)fd;
    if ((ULONG)request == (ULONG)FIONBIO)
    {
        /* posixc asks for the current mode with a NULL argument */
        if (arg)
            event_set_nonblock(file, *(int *)arg != 0);
        else
            result = file->nonblock ? 1 : 0;
        return result;
    }
    if ((ULONG)request == (ULONG)FIONREAD && arg)
    {
        *(int *)arg = sizeof(UQUAD);
        return 0;
    }
    *error = ENOTTY;
    return -1;
}

static LONG event_fcntl(APTR data, LONG fd, LONG cmd, IPTR arg, LONG *error)
{
    struct event_binding *binding = data;
    LONG result;

    (void)fd;
    switch (cmd)
    {
    case F_GETFD:
        return __atomic_load_n(&binding->flags, __ATOMIC_RELAXED);
    case F_SETFD:
        if (arg & ~((IPTR)FD_CLOEXEC))
            break;
        __atomic_store_n(&binding->flags, (LONG)arg, __ATOMIC_RELAXED);
        return 0;
    case F_GETFL:
        return O_RDWR | (binding->file->nonblock ? O_NONBLOCK : 0);
    case F_SETFL:
        event_set_nonblock(binding->file, (arg & O_NONBLOCK) != 0);
        return 0;
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
        *error = event_new_binding(binding->file, (LONG)arg,
                                   cmd == F_DUPFD_CLOEXEC ? FD_CLOEXEC : 0,
                                   FALSE, &result);
        return *error ? -1 : result;
    }
    *error = EINVAL;
    return -1;
}

static LONG event_dup(APTR data, LONG fd, LONG newfd, LONG *error)
{
    struct event_binding *binding = data;

    (void)fd;
    *error = event_new_binding(binding->file, newfd, 0, TRUE, &newfd);
    return *error ? -1 : 0;
}

const struct fd_hooks fd_event_hooks = {
    .fdh_Version = FD_HOOKS_VERSION,
    .fdh_read = event_read,
    .fdh_write = event_write,
    .fdh_close = event_close,
    .fdh_ioctl = event_ioctl,
    .fdh_fcntl = event_fcntl,
    .fdh_dup = event_dup,
    .fdh_poll = event_poll,
    .fdh_Flags = FDHF_PROGRAM,
};

static LONG event_create(struct fd_base *libBase, ULONG initval, ULONG flags, LONG *outfd)
{
    struct event_file *file;
    LONG error;

    if (!outfd ||
        (flags & ~(FD_EVENT_SEMAPHORE | FD_EVENT_NONBLOCK | FD_EVENT_CLOEXEC)))
        return EINVAL;
    file = AllocVec(sizeof(*file), MEMF_PUBLIC | MEMF_CLEAR);
    if (!file)
        return ENOMEM;
    /* The file keeps the library open until its last number is closed. */
    file->base = OpenLibrary((CONST_STRPTR)"fd.library", 54);
    if (file->base != &libBase->fd_LibNode)
    {
        if (file->base)
            CloseLibrary(file->base);
        FreeVec(file);
        return ENOSYS;
    }
    InitSemaphore(&file->lock);
    NEWLIST((struct List *)&file->waiters);
    file->count = initval;
    file->semaphore = (flags & FD_EVENT_SEMAPHORE) != 0;
    file->nonblock = (flags & FD_EVENT_NONBLOCK) != 0;
    error = event_new_binding(file, 3, (flags & FD_EVENT_CLOEXEC) ? FD_CLOEXEC : 0,
                              FALSE, outfd);
    if (error)
    {
        CloseLibrary(file->base);
        FreeVec(file);
    }
    return error;
}

#ifndef FD_POLL_HOST_FIXTURE
/*****************************************************************************

    NAME */
        AROS_LH3(LONG, FD_CreateEvent,

/*  SYNOPSIS */
        AROS_LHA(ULONG, initval, D0),
        AROS_LHA(ULONG, flags, D1),
        AROS_LHA(LONG *, outfd, A0),

/*  LOCATION */
        struct fd_base *, FDBase, 24, FD)

/*  FUNCTION
        Create an event counter descriptor, as Linux eventfd() does.

    INPUTS
        initval - initial counter value.
        flags   - FD_EVENT_SEMAPHORE, FD_EVENT_NONBLOCK, FD_EVENT_CLOEXEC.
        outfd   - receives the descriptor, numbered 3 or above.

    RESULT
        0, or EINVAL, ENOMEM, ENOSYS.

    NOTES
        read(), write(), close(), fcntl(), ioctl(FIONBIO), dup() and
        FD_Poll() act on it through its owner hooks.

    SEE ALSO
        FD_Poll()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    return event_create(FDBase, initval, flags, outfd);

    AROS_LIBFUNC_EXIT
}
#endif
