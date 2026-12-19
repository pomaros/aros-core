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

    - a PIPE: handle asks the handler (dos/pipe.h, ACTION_PIPE_POLL), which
      also signals the waiting task when the pipe changes;
    - a console handle (interactive, not a pipe) is readable when the
      handler has a character for it; an ACTION_WAIT_CHAR kept outstanding
      per handle signals the waiting task when one comes. A handler that
      answers it with an error (no support, or its single wait slot taken)
      makes the handle always ready, as a file;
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

/* How long one ACTION_WAIT_CHAR may stay with the console handler. It only
   bounds how long a close may wait for the packet to come back; a character
   wakes the waiter at once. */
#define TTY_WAIT_MICROS 1000000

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
        state = DoPkt(fh->fh_Type, ACTION_PIPE_POLL, fh->fh_Arg1, 0, PIPE_POLL_QUERY, 0, 0);
    if (state & PIPE_POLL_OK)
        kind = _FCB_POLL_PIPE;
    else if (IsInteractive(file->handle))
        kind = _FCB_POLL_TTY;
    else
        kind = _FCB_POLL_PLAIN;
    __atomic_or_fetch(&file->privflags, kind, __ATOMIC_RELAXED);
    return kind;
}

/* --- pipes --- */

static void pipe_disarm(struct fd_poll_arm *arm)
{
    struct PipePoll *poll = arm->fpa_Private[0];
    fcb *file = arm->fpa_Private[1];
    struct FileHandle *fh = BADDR(file->handle);

    DoPkt(fh->fh_Type, ACTION_PIPE_POLL, fh->fh_Arg1, (SIPTR)poll, PIPE_POLL_DISARM, 0, 0);
    FreeVec(poll);
}

static UWORD pipe_poll(fcb *file, UWORD events, struct fd_poll_arm *arm)
{
    struct FileHandle *fh = BADDR(file->handle);
    struct PipePoll *poll = NULL;
    SIPTR state;

    if (arm)
    {
        poll = AllocVec(sizeof(*poll), MEMF_PUBLIC | MEMF_CLEAR);
        if (!poll)
        {
            arm->fpa_Error = ENOMEM;
            return 0;
        }
        poll->pp_Task = arm->fpa_Task;
        poll->pp_Signals = arm->fpa_Signals;
        poll->pp_Events = events & (PIPE_POLL_IN | PIPE_POLL_OUT);
    }
    state = DoPkt(fh->fh_Type, ACTION_PIPE_POLL, fh->fh_Arg1, (SIPTR)poll,
                  arm ? PIPE_POLL_ARM : PIPE_POLL_QUERY, 0, 0);
    if (!(state & PIPE_POLL_OK))
    {
        FreeVec(poll);
        if (arm)
            arm->fpa_Error = EIO;
        return 0;
    }
    if (arm)
    {
        arm->fpa_Private[0] = poll;
        arm->fpa_Private[1] = file;
        arm->fpa_Disarm = pipe_disarm;
    }
    return state & (PIPE_POLL_IN | PIPE_POLL_OUT | PIPE_POLL_ERR | PIPE_POLL_HUP);
}

BOOL __fcb_set_pipe_nonblock(fcb *file, BOOL nonblock)
{
    struct FileHandle *fh = BADDR(file->handle);

    if ((file->privflags & _FCB_ISDIR) || !file->handle || fcb_kind(file) != _FCB_POLL_PIPE)
        return FALSE;
    return DoPkt(fh->fh_Type, ACTION_PIPE_SET_NONBLOCK, fh->fh_Arg1, nonblock, 0, 0, 0) != 0;
}

/* --- consoles --- */

/*
    One ACTION_WAIT_CHAR at a time per handle, sent when a wait arms and
    kept with the handler across waits until it comes back. Its reply port
    signals the task that is armed now; between waits it signals nobody.
    __releasefcb() takes the packet back before the handle goes.
*/
struct __fcb_ttywatch
{
    struct SignalSemaphore lock;
    struct MsgPort port;
    struct StandardPacket packet;
    BOOL sent;
    BOOL broken; /* the handler answered WAIT_CHAR with an error */
};

static void tty_target(struct __fcb_ttywatch *watch, struct Task *task, ULONG signals)
{
    BYTE bit = 0;

    if (task)
        while (!(signals & (1UL << bit)))
            bit++;
    Disable();
    watch->port.mp_SigTask = task;
    watch->port.mp_SigBit = bit;
    watch->port.mp_Flags = task ? PA_SIGNAL : PA_IGNORE;
    Enable();
}

static void tty_disarm(struct fd_poll_arm *arm)
{
    struct __fcb_ttywatch *watch = arm->fpa_Private[0];

    ObtainSemaphore(&watch->lock);
    tty_target(watch, NULL, 0);
    ReleaseSemaphore(&watch->lock);
}

void __posixc_ttywatch_release(fcb *file)
{
    struct __fcb_ttywatch *watch = file->ttywatch;
    BYTE bit;

    if (!watch)
        return;
    file->ttywatch = NULL;
    if (watch->sent)
    {
        /* back within TTY_WAIT_MICROS at most */
        bit = AllocSignal(-1);
        if (bit >= 0)
        {
            tty_target(watch, FindTask(NULL), 1UL << bit);
            while (!GetMsg(&watch->port))
                Wait(1UL << bit);
            tty_target(watch, NULL, 0);
            FreeSignal(bit);
        }
        else
        {
            while (!GetMsg(&watch->port))
                Delay(1);
        }
    }
    FreeVec(watch);
}

static UWORD tty_poll(fcb *file, struct fd_poll_arm *arm)
{
    struct FileHandle *fh = BADDR(file->handle);
    struct __fcb_ttywatch *watch;

    if (arm)
    {
        __fcb_lock(file);
        watch = file->ttywatch;
        if (!watch)
        {
            watch = AllocVec(sizeof(*watch), MEMF_PUBLIC | MEMF_CLEAR);
            if (watch)
            {
                InitSemaphore(&watch->lock);
                watch->port.mp_Node.ln_Type = NT_MSGPORT;
                watch->port.mp_Flags = PA_IGNORE;
                NEWLIST(&watch->port.mp_MsgList);
                watch->packet.sp_Msg.mn_Node.ln_Name = (char *)&watch->packet.sp_Pkt;
                watch->packet.sp_Pkt.dp_Link = &watch->packet.sp_Msg;
                file->ttywatch = watch;
            }
        }
        __fcb_unlock(file);
        if (!watch)
        {
            arm->fpa_Error = ENOMEM;
            return 0;
        }
        ObtainSemaphore(&watch->lock);
        if (watch->sent && GetMsg(&watch->port))
        {
            watch->sent = FALSE;
            /* FALSE with an error: the handler cannot wait for a character
               (not implemented, or its one wait slot is taken) */
            if (!watch->packet.sp_Pkt.dp_Res1 && watch->packet.sp_Pkt.dp_Res2)
                watch->broken = TRUE;
        }
        if (watch->broken)
        {
            ReleaseSemaphore(&watch->lock);
            return POLLIN | POLLOUT;
        }
        tty_target(watch, arm->fpa_Task, arm->fpa_Signals);
        if (!watch->sent)
        {
            watch->packet.sp_Pkt.dp_Type = ACTION_WAIT_CHAR;
            watch->packet.sp_Pkt.dp_Arg1 = TTY_WAIT_MICROS;
            watch->packet.sp_Pkt.dp_Port = &watch->port;
            SendPkt(&watch->packet.sp_Pkt, fh->fh_Type, &watch->port);
            watch->sent = TRUE;
        }
        ReleaseSemaphore(&watch->lock);
        arm->fpa_Private[0] = watch;
        arm->fpa_Disarm = tty_disarm;
    }
    /* After arming: a character that comes later replies to the packet. */
    return (WaitForChar(file->handle, 0) ? POLLIN : 0) | POLLOUT;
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
    switch (fcb_kind(file))
    {
    case _FCB_POLL_PIPE:
        return pipe_poll(file, events, arm);
    case _FCB_POLL_TTY:
        return tty_poll(file, arm);
    default:
        return POLLIN | POLLOUT;
    }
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
