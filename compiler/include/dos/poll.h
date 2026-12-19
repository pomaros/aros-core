/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.
*/
#ifndef DOS_POLL_H
#define DOS_POLL_H

#include <exec/types.h>
#include <exec/nodes.h>

/* ACTION_POLL: the readiness of a handle, for poll()/select(), from any
 * handler that supports it (PIPE:, CON:/RAW:, the sshd and pty consoles).
 * Send to fh_Type with fh_Arg1 in Arg1.
 * Arg2 = struct DosPoll *, Arg3 = DOSPOLL_QUERY, _ARM or _DISARM.
 * Res1 = DOSPOLL_OK | the handle's state and no other bit; 0 with Res2 set
 * on failure (ERROR_ACTION_NOT_KNOWN from a handler without readiness).
 * State, with the values of <poll.h>: IN when a read would return at once
 * with data; OUT when a write would progress; HUP on a read handle when the
 * other end is gone (a read returns end of file); ERR on a write handle
 * whose reader is gone. OUT and HUP never come together.
 * ARM queues the DosPoll in the handler: from then on every change that
 * can concern dpl_Events (IN and/or OUT), HUP or ERR does
 * Signal(dpl_Task, dpl_Signals), and the state returned is taken after the
 * arming, so no change falls between. Any number of handles and tasks may
 * be armed on one object. Signals are hints. DISARM unqueues it; after the
 * reply the handler no longer signals or touches it. The structure belongs
 * to the caller; dpl_Node and dpl_Key are the handler's. While it is armed
 * the caller keeps the structure, the task and the handle it armed through:
 * it disarms before it closes the handle. The open handle is what keeps the
 * handler and its port there for the DISARM.
 * A QUERY changes nothing that can be seen (a console does not open its
 * window for it; an ARM, the start of a wait, does) and may pass a NULL
 * DosPoll.
 */
#define ACTION_POLL         0x504f4c4cL /* 'POLL' */
#define DOSPOLL_QUERY       0
#define DOSPOLL_ARM         1
#define DOSPOLL_DISARM      2
#define DOSPOLL_IN          0x0001
#define DOSPOLL_OUT         0x0004
#define DOSPOLL_ERR         0x0008
#define DOSPOLL_HUP         0x0010
#define DOSPOLL_OK          0x80000000UL

struct DosPoll
{
    struct MinNode dpl_Node;
    APTR dpl_Key;
    struct Task *dpl_Task;
    ULONG dpl_Signals;
    ULONG dpl_Events;
};

#endif /* DOS_POLL_H */
