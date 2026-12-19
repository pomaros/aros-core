/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    One readiness wait over descriptors of every owner.

    Each entry is scanned through its provider's readiness hook. When none
    is ready the providers arm a notification that signals this task on a
    signal of its own, the timer request replies to the same signal, and
    the task sleeps in Wait() together with the caller's signals. After a
    wake every notification is withdrawn and the entries are scanned and
    armed again; the deadline is the timer's, sent once.
*/

#ifndef FD_POLL_HOST_FIXTURE
#include <aros/libcall.h>
#include <proto/exec.h>
#include <proto/fd.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <devices/timer.h>
#include <errno.h>
#include <string.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE
#endif

#define POLL_SCANNED (FD_POLLIN | FD_POLLPRI | FD_POLLOUT)
#define POLL_STACK_ENTRIES 8

struct poll_slot
{
    struct fd_lease lease;
    fd_poll_fn poll;
    APTR object;
    UWORD want;
    BOOL armed;
    struct fd_poll_arm arm;
};

/* The requested bits a provider is asked about. */
static UWORD poll_wanted(UWORD events)
{
    UWORD want = events & POLL_SCANNED;

    if (events & FD_POLLRDNORM)
        want |= FD_POLLIN;
    if (events & FD_POLLRDBAND)
        want |= FD_POLLPRI;
    if (events & (FD_POLLWRNORM | FD_POLLWRBAND))
        want |= FD_POLLOUT;
    return want;
}

/* The requested bits a provider's state satisfies, plus ERR and HUP. */
static UWORD poll_reported(UWORD events, UWORD state)
{
    UWORD revents = state & (FD_POLLERR | FD_POLLHUP | FD_POLLNVAL);

    if (state & FD_POLLIN)
        revents |= events & (FD_POLLIN | FD_POLLRDNORM);
    if (state & FD_POLLPRI)
        revents |= events & (FD_POLLPRI | FD_POLLRDBAND);
    if (state & FD_POLLOUT)
        revents |= events & (FD_POLLOUT | FD_POLLWRNORM | FD_POLLWRBAND);
    return revents;
}

static void poll_disarm(struct poll_slot *slots, ULONG count)
{
    ULONG i;

    for (i = 0; i < count; i++)
    {
        if (slots[i].armed)
        {
            slots[i].armed = FALSE;
            slots[i].arm.fpa_Disarm(&slots[i].arm);
        }
    }
}

/*
    One pass over the entries. With task set, entries are armed until the
    first ready one is found; the rest are only scanned. Entries already
    marked NVAL keep their result.
*/
static LONG poll_scan(struct fd_pollsource *sources, struct poll_slot *slots,
                      ULONG count, struct Task *task, ULONG mask, LONG *error)
{
    LONG ready = 0;
    ULONG i;

    *error = 0;
    for (i = 0; i < count; i++)
    {
        struct poll_slot *slot = &slots[i];
        struct fd_poll_arm *arm = NULL;
        UWORD state;

        if (!slot->poll)
        {
            if (sources[i].fd_Revents)
                ready++;
            continue;
        }
        if (task && ready == 0)
        {
            arm = &slot->arm;
            arm->fpa_Node.mln_Succ = NULL;
            arm->fpa_Node.mln_Pred = NULL;
            arm->fpa_Task = task;
            arm->fpa_Signals = mask;
            arm->fpa_Events = slot->want;
            arm->fpa_Reserved = 0;
            arm->fpa_Error = 0;
            arm->fpa_Disarm = NULL;
            arm->fpa_Private[0] = NULL;
            arm->fpa_Private[1] = NULL;
        }
        state = slot->poll(slot->object, sources[i].fd_Fd, slot->want, arm);
        if (arm)
        {
            if (arm->fpa_Disarm)
                slot->armed = TRUE;
            if (arm->fpa_Error)
            {
                *error = arm->fpa_Error;
                return 0;
            }
        }
        sources[i].fd_Revents = poll_reported(sources[i].fd_Events, state);
        if (sources[i].fd_Revents)
            ready++;
    }
    return ready;
}

static LONG poll_admit(struct fd_base *FDBaseP, struct fd_pollsource *sources,
                       struct poll_slot *slots, ULONG count, BOOL *invalid)
{
    struct Library *FDBase = &FDBaseP->fd_LibNode;
    ULONG i;
    LONG error;

    *invalid = FALSE;
    for (i = 0; i < count; i++)
    {
        struct poll_slot *slot = &slots[i];

        sources[i].fd_Revents = 0;
        slot->want = poll_wanted(sources[i].fd_Events);
        if (sources[i].fd_Poll)
        {
            slot->poll = sources[i].fd_Poll;
            slot->object = sources[i].fd_Object;
            continue;
        }
        if (sources[i].fd_Fd < 0)
            continue;
        error = FD_Acquire(sources[i].fd_Fd, &slot->lease);
        /* A number reserved by an owner without hooks (a C library's own
           descriptor named by number) is valid but not pollable here. */
        if (error == EBADF && FD_GetOwner(sources[i].fd_Fd) != FD_OWNER_NONE)
            return EOPNOTSUPP;
        if (error == EBADF)
        {
            sources[i].fd_Revents = FD_POLLNVAL;
            *invalid = TRUE;
            continue;
        }
        if (error)
            return error;
        if (!slot->lease.hooks || slot->lease.hooks->fdh_Version < 2 ||
            !slot->lease.hooks->fdh_poll)
            return EOPNOTSUPP;
        slot->poll = slot->lease.hooks->fdh_poll;
        slot->object = slot->lease.data;
    }
    return 0;
}

static void poll_release(struct fd_base *FDBaseP, struct poll_slot *slots, ULONG count)
{
    struct Library *FDBase = &FDBaseP->fd_LibNode;
    ULONG i;

    for (i = 0; i < count; i++)
        if (slots[i].lease.private_record)
            FD_Release(&slots[i].lease);
}

static LONG poll_wait(struct fd_base *FDBaseP, struct fd_pollsource *sources,
                      ULONG count, const struct timeval *timeout,
                      ULONG *signals, LONG *ready)
{
    struct poll_slot stack_slots[POLL_STACK_ENTRIES];
    struct poll_slot *slots = stack_slots;
    struct MsgPort port;
    struct timerequest timer;
    BOOL timer_open = FALSE, timer_sent = FALSE, invalid;
    ULONG caller = signals ? *signals : 0, received = 0, mask = 0;
    struct Task *me;
    BYTE sigbit = -1;
    LONG error = 0, n = 0;
    ULONG i;

    if (!ready)
        return EINVAL;
    *ready = 0;
    if ((count && !sources) || count > FD_POLL_MAX ||
        (timeout && timeout->tv_micro >= 1000000))
        return EINVAL;

    if (count > POLL_STACK_ENTRIES)
    {
        slots = AllocVec(count * sizeof(*slots), MEMF_ANY | MEMF_CLEAR);
        if (!slots)
            return ENOMEM;
    }
    else
    {
        for (i = 0; i < count; i++)
        {
            slots[i].lease.owner = FD_OWNER_NONE;
            slots[i].lease.hooks = NULL;
            slots[i].lease.data = NULL;
            slots[i].lease.private_record = NULL;
            slots[i].poll = NULL;
            slots[i].object = NULL;
            slots[i].armed = FALSE;
        }
    }

    error = poll_admit(FDBaseP, sources, slots, count, &invalid);
    if (error)
        goto done;

    n = poll_scan(sources, slots, count, NULL, 0, &error);
    if (error || n || invalid ||
        (timeout && timeout->tv_secs == 0 && timeout->tv_micro == 0))
        goto done;

    me = FindTask(NULL);
    sigbit = AllocSignal(-1);
    if (sigbit < 0)
    {
        error = EAGAIN;
        goto done;
    }
    mask = 1UL << sigbit;

    if (timeout)
    {
        /*
         * The timer replies to a port on the wait's own signal. A port that
         * exec did not create starts cleared: on an SMP kernel it carries a
         * spinlock that PutMsg() takes, and the timer replies from its
         * interrupt.
         */
        memset(&port, 0, sizeof(port));
        memset(&timer, 0, sizeof(timer));
        port.mp_Node.ln_Type = NT_MSGPORT;
        port.mp_Flags = PA_SIGNAL;
        port.mp_SigBit = sigbit;
        port.mp_SigTask = me;
        NEWLIST(&port.mp_MsgList);
        timer.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        timer.tr_node.io_Message.mn_ReplyPort = &port;
        timer.tr_node.io_Message.mn_Length = sizeof(timer);
        if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_MICROHZ,
                       (struct IORequest *)&timer, 0) != 0)
        {
            error = ENOMEM;
            goto done;
        }
        timer_open = TRUE;
        timer.tr_node.io_Command = TR_ADDREQUEST;
        timer.tr_time.tv_secs = timeout->tv_secs;
        timer.tr_time.tv_micro = timeout->tv_micro;
        SendIO((struct IORequest *)&timer);
        timer_sent = TRUE;
    }

    for (;;)
    {
        ULONG got;

        SetSignal(0, mask);
        n = poll_scan(sources, slots, count, me, mask, &error);
        if (error || n)
            break;
        if (timer_sent && CheckIO((struct IORequest *)&timer))
            break;

        got = Wait(mask | caller);
        poll_disarm(slots, count);

        if (got & caller)
        {
            received = got & caller;
            n = poll_scan(sources, slots, count, NULL, 0, &error);
            break;
        }
        if (timer_sent && CheckIO((struct IORequest *)&timer))
        {
            n = poll_scan(sources, slots, count, NULL, 0, &error);
            break;
        }
    }

done:
    poll_disarm(slots, count);
    if (timer_sent)
    {
        if (!CheckIO((struct IORequest *)&timer))
            AbortIO((struct IORequest *)&timer);
        WaitIO((struct IORequest *)&timer);
    }
    if (timer_open)
        CloseDevice((struct IORequest *)&timer);
    if (sigbit >= 0)
    {
        SetSignal(0, mask);
        FreeSignal(sigbit);
    }
    poll_release(FDBaseP, slots, count);
    if (slots != stack_slots)
        FreeVec(slots);
    if (signals)
        *signals = received;
    if (error)
    {
        for (i = 0; i < count; i++)
            sources[i].fd_Revents = 0;
        return error;
    }
    *ready = n;
    return 0;
}

#ifndef FD_POLL_HOST_FIXTURE
/*****************************************************************************

    NAME */
        AROS_LH5(LONG, FD_Poll,

/*  SYNOPSIS */
        AROS_LHA(struct fd_pollsource *, sources, A0),
        AROS_LHA(ULONG, count, D0),
        AROS_LHA(const struct timeval *, timeout, A1),
        AROS_LHA(ULONG *, signals, A2),
        AROS_LHA(LONG *, ready, A3),

/*  LOCATION */
        struct fd_base *, FDBase, 23, FD)

/*  FUNCTION
        Wait until descriptors are ready, a timeout passes or one of the
        caller's signals arrives.

    INPUTS
        sources - count entries; see struct fd_pollsource in
                  <libraries/fd.h>.
        count   - number of entries, at most FD_POLL_MAX. Zero is a plain
                  timed or interruptible sleep.
        timeout - NULL to wait without limit; zero to scan once.
        signals - NULL, or Exec signals that also end the wait; on return
                  the ones that arrived.
        ready   - receives the number of entries with revents set.

    RESULT
        0 or an errno value (EINVAL, EOPNOTSUPP, EAGAIN, ENOMEM).

    NOTES
        Entries are leased for the whole call. The wait sleeps in Wait()
        and is woken by the providers' notifications; it never slices
        time to look again.

    SEE ALSO
        FD_CreateEvent()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    return poll_wait(FDBase, sources, count, timeout, signals, ready);

    AROS_LIBFUNC_EXIT
}
#endif
