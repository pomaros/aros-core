/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The readiness wait behind poll(), ppoll(), select() and pselect(): one
    fd.library FD_Poll() over every kind of descriptor.

    Descriptors of other owners (sockets, event counters, buffers) are
    handed to fd.library by number and leased there. posixc's own
    descriptors, the process-local standard streams included, are open DOS
    handles that this library resolves and retains for the call, and whose
    readiness the provider below reports:

    - a handle whose handler answers ACTION_POLL (dos/poll.h: PIPE:,
      CON:/RAW:, the sshd and pty consoles) asks the handler, which also
      signals the waiting task when the object changes. Each wait arms its
      own request, so any number of tasks can wait on one console or pipe;
    - an interactive handle whose handler does not know ACTION_POLL is
      always ready, as a file: nothing could wake the wait;
    - a pidfd_open() descriptor is readable once its child has exited
      (__posixc_children.c);
    - anything else (files, NIL:, directories) is always ready, as on
      every POSIX system.

    A POSIX signal ends the wait with EINTR: posixc delivers SIGINT as the
    Exec break signal (see sigsuspend()), which the wait takes as a caller
    signal while SIGINT is not blocked.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/fd.h>
#include <libraries/fd.h>
#include <dos/dosextens.h>
#include <dos/pipe.h>
#include <dos/poll.h>
#include <exec/memory.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>

#include "__posixc_intbase.h"
#include "__fdesc.h"
#include "__cwd_runtime.h"
#include "__posixc_poll.h"
#include "__posixc_children.h"

#define POLL_STACK_ENTRIES 8

/* A readiness answer is DOSPOLL_OK and state bits, nothing else: DOSTRUE
   from a handler that says yes to every packet is not one. */
static BOOL handler_answered(SIPTR state)
{
    return (state & DOSPOLL_OK) &&
        !((IPTR)state & ~(IPTR)(DOSPOLL_OK | DOSPOLL_IN | DOSPOLL_OUT |
                                DOSPOLL_ERR | DOSPOLL_HUP));
}

static ULONG fcb_kind(fcb *file)
{
    struct FileHandle *fh = BADDR(file->handle);
    unsigned int kind = __atomic_load_n(&file->privflags, __ATOMIC_RELAXED) & _FCB_POLL_MASK;
    SIPTR state;

    if (kind)
        return kind;
    if (!fh->fh_Type)
        state = 0; /* NIL: has no handler */
    else
    {
        state = DoPkt(fh->fh_Type, ACTION_POLL, fh->fh_Arg1, 0, DOSPOLL_QUERY, 0, 0);
        /* Only "I do not know this packet" says what the handle is for
           good; any other failure may not come back the next time. */
        if (!state && IoErr() != ERROR_ACTION_NOT_KNOWN)
            return _FCB_POLL_PLAIN;
    }
    kind = handler_answered(state) ? _FCB_POLL_HANDLER : _FCB_POLL_PLAIN;
    __atomic_or_fetch(&file->privflags, kind, __ATOMIC_RELAXED);
    return kind;
}

/* --- handles whose handler reports readiness (ACTION_POLL) --- */

/* One per armed wait. The handler and handle are kept from the arming, so
   the disarm reaches the handler that holds the request even if the
   descriptor's handle has changed since (__updatestdio()). */
struct handler_arm
{
    struct DosPoll poll;
    struct MsgPort *port;
    SIPTR arg1;
};

static void handler_disarm(struct fd_poll_arm *arm)
{
    struct handler_arm *ha = arm->fpa_Private[0];

    DoPkt(ha->port, ACTION_POLL, ha->arg1, (SIPTR)&ha->poll, DOSPOLL_DISARM, 0, 0);
    FreeVec(ha);
}

static UWORD handler_poll(fcb *file, UWORD events, struct fd_poll_arm *arm)
{
    struct FileHandle *fh = BADDR(file->handle);
    struct handler_arm *ha = NULL;
    SIPTR state;

    if (arm)
    {
        ha = AllocVec(sizeof(*ha), MEMF_PUBLIC | MEMF_CLEAR);
        if (!ha)
        {
            arm->fpa_Error = ENOMEM;
            return 0;
        }
        ha->poll.dpl_Task = arm->fpa_Task;
        ha->poll.dpl_Signals = arm->fpa_Signals;
        ha->poll.dpl_Events = events & (DOSPOLL_IN | DOSPOLL_OUT);
        ha->port = fh->fh_Type;
        ha->arg1 = fh->fh_Arg1;
    }
    state = DoPkt(fh->fh_Type, ACTION_POLL, fh->fh_Arg1, ha ? (SIPTR)&ha->poll : 0,
                  arm ? DOSPOLL_ARM : DOSPOLL_QUERY, 0, 0);
    if (!handler_answered(state))
    {
        FreeVec(ha);
        if (arm)
            arm->fpa_Error = EIO;
        return 0;
    }
    if (arm)
    {
        arm->fpa_Private[0] = ha;
        arm->fpa_Disarm = handler_disarm;
    }
    return state & (DOSPOLL_IN | DOSPOLL_OUT | DOSPOLL_ERR | DOSPOLL_HUP);
}

BOOL __fcb_set_pipe_nonblock(fcb *file, BOOL nonblock)
{
    struct FileHandle *fh = BADDR(file->handle);

    /* Only PIPE: knows the packet; a console answers it with an error, and
       its mode is then changed with ChangeMode(). */
    if ((file->privflags & _FCB_ISDIR) || !file->handle || fcb_kind(file) != _FCB_POLL_HANDLER)
        return FALSE;
    return DoPkt(fh->fh_Type, ACTION_PIPE_SET_NONBLOCK, fh->fh_Arg1, nonblock, 0, 0, 0) != 0;
}

/* --- the provider for posixc's own descriptors --- */

static UWORD fcb_poll(APTR data, LONG fd, UWORD events, struct fd_poll_arm *arm)
{
    fcb *file = data;

    (void)fd;
    if (file->pidfd)
        return __posixc_children_poll(file->pidfd->children, file->pidfd->pid, arm);
    if ((file->privflags & _FCB_ISDIR) || !file->handle)
        return file->handle ? (POLLIN | POLLOUT) : POLLNVAL;
    if (fcb_kind(file) == _FCB_POLL_HANDLER)
        return handler_poll(file, events, arm);
    return POLLIN | POLLOUT;
}

static UWORD nval_poll(APTR data, LONG fd, UWORD events, struct fd_poll_arm *arm)
{
    (void)data; (void)fd; (void)events; (void)arm;
    return POLLNVAL;
}

int __posixc_wait(struct pollfd *fds, nfds_t nfds, const struct timeval *timeout,
                  const sigset_t *mask)
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();
    struct fd_pollsource stack_sources[POLL_STACK_ENTRIES], *sources = stack_sources;
    struct Library *FDBase;
    sigset_t saved;
    ULONG signals;
    LONG ready = 0, error = 0;
    nfds_t i, admitted = 0;

    if (nfds > FD_POLL_MAX)
    {
        errno = EINVAL;
        return -1;
    }
    if (nfds && !fds)
    {
        errno = EFAULT;
        return -1;
    }
    FDBase = OpenLibrary("fd.library", 54);
    if (!FDBase)
    {
        errno = ENOSYS;
        return -1;
    }
    if (nfds > POLL_STACK_ENTRIES)
    {
        sources = AllocVec(nfds * sizeof(*sources), MEMF_ANY);
        if (!sources)
        {
            CloseLibrary(FDBase);
            errno = ENOMEM;
            return -1;
        }
    }
    for (admitted = 0; admitted < nfds; admitted++)
    {
        struct fd_pollsource *s = &sources[admitted];
        int admission;
        fcb *file;

        s->fd_Fd = fds[admitted].fd;
        s->fd_Events = (UWORD)fds[admitted].events;
        s->fd_Revents = 0;
        s->fd_Poll = NULL;
        s->fd_Object = NULL;
        if (s->fd_Fd < 0)
            continue;
        file = __holdfcb(s->fd_Fd, &admission);
        if (file)
        {
            s->fd_Poll = fcb_poll;
            s->fd_Object = file;
        }
        else if (admission)
        {
            error = admission;
            break;
        }
        else if (FD_GetOwner(s->fd_Fd) == FD_OWNER_POSIXC)
            /* another program's descriptor: not one of ours */
            s->fd_Poll = nval_poll;
    }

    if (!error)
    {
        if (mask)
        {
            saved = PosixCBase->sigmask;
            PosixCBase->sigmask = *mask;
        }
        signals = sigismember(&PosixCBase->sigmask, SIGINT) ? 0 : SIGBREAKF_CTRL_C;
        error = FD_Poll(sources, nfds, timeout, &signals, &ready);
        if (!error)
        {
            for (i = 0; i < nfds; i++)
                fds[i].revents = (short)sources[i].fd_Revents;
            if (signals & SIGBREAKF_CTRL_C)
            {
                if (ready == 0)
                {
                    /* as sigsuspend(): under the wait's mask */
                    raise(SIGINT);
                    error = EINTR;
                }
                else
                    /* the descriptors win; the break stays for the next call */
                    SetSignal(SIGBREAKF_CTRL_C, SIGBREAKF_CTRL_C);
            }
        }
        if (mask)
            PosixCBase->sigmask = saved;
    }

    for (i = 0; i < admitted; i++)
        if (sources[i].fd_Poll == fcb_poll)
            __releasefcb(sources[i].fd_Object);
    if (sources != stack_sources)
        FreeVec(sources);
    CloseLibrary(FDBase);
    if (error)
    {
        errno = error;
        return -1;
    }
    return ready;
}

int __posixc_select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
                    const struct timeval *timeout, const sigset_t *mask)
{
    struct pollfd stack_fds[POLL_STACK_ENTRIES], *fds = stack_fds;
    nfds_t count = 0, k;
    int fd, ready, result = 0;

    if (nfds < 0 || (timeout && timeout->tv_usec >= 1000000))
    {
        errno = EINVAL;
        return -1;
    }
    for (fd = 0; fd < nfds; fd++)
        if ((readfds && FD_ISSET(fd, readfds)) || (writefds && FD_ISSET(fd, writefds)) ||
            (exceptfds && FD_ISSET(fd, exceptfds)))
            count++;
    if (count > POLL_STACK_ENTRIES)
    {
        fds = AllocVec(count * sizeof(*fds), MEMF_ANY);
        if (!fds)
        {
            errno = ENOMEM;
            return -1;
        }
    }
    for (fd = 0, k = 0; fd < nfds; fd++)
    {
        short events = 0;
        if (readfds && FD_ISSET(fd, readfds))
            events |= POLLIN;
        if (writefds && FD_ISSET(fd, writefds))
            events |= POLLOUT;
        if (exceptfds && FD_ISSET(fd, exceptfds))
            events |= POLLPRI;
        if (events)
        {
            fds[k].fd = fd;
            fds[k].events = events;
            fds[k].revents = 0;
            k++;
        }
    }

    ready = __posixc_wait(fds, count, timeout, mask);
    if (ready < 0)
        result = -1;
    else
    {
        for (k = 0; k < count; k++)
            if (fds[k].revents & POLLNVAL)
            {
                errno = EBADF;
                result = -1;
                break;
            }
    }
    if (result == 0)
    {
        /* Linux's mapping: hangup and errors make a descriptor readable,
           errors make it writable; select() counts bits, not descriptors */
        for (fd = 0; fd < nfds; fd++)
        {
            if (readfds) FD_CLR(fd, readfds);
            if (writefds) FD_CLR(fd, writefds);
            if (exceptfds) FD_CLR(fd, exceptfds);
        }
        for (k = 0; k < count; k++)
        {
            short ev = fds[k].events, re = fds[k].revents;
            if ((ev & POLLIN) && (re & (POLLIN | POLLHUP | POLLERR)))
            {
                FD_SET(fds[k].fd, readfds);
                result++;
            }
            if ((ev & POLLOUT) && (re & (POLLOUT | POLLERR)))
            {
                FD_SET(fds[k].fd, writefds);
                result++;
            }
            if ((ev & POLLPRI) && (re & POLLPRI))
            {
                FD_SET(fds[k].fd, exceptfds);
                result++;
            }
        }
    }
    if (fds != stack_fds)
        FreeVec(fds);
    return result;
}
