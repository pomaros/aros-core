/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * SPDX-License-Identifier: APL-1.1
 */
#ifndef DOS_PIPE_H
#define DOS_PIPE_H

/* PIPE: handler extensions. Send to fh_Type with fh_Arg1 in Arg1.
 * SET_NONBLOCK: Arg2 != 0 makes reads and writes on this handle
 * non-blocking. Empty reads fail with ERROR_PIPE_WOULD_BLOCK while a writer
 * is open; EOF and zero-length reads still return zero. A write to a full
 * pipe fails with ERROR_PIPE_WOULD_BLOCK; one that partly fits returns the
 * count that fitted.
 */
#define ACTION_PIPE_SET_NONBLOCK 0x50534e42L /* 'PSNB' */
#define ERROR_PIPE_WOULD_BLOCK   0x50574f42L /* 'PWOB' */

#include <exec/nodes.h>

/* POLL: the readiness of a pipe handle, for poll()/select().
 * Arg2 = struct PipePoll *, Arg3 = PIPE_POLL_QUERY, _ARM or _DISARM.
 * Res1 = PIPE_POLL_OK | the handle's state; 0 with Res2 set on failure.
 * State, with the values of <poll.h>: IN when the pipe holds data; HUP on a
 * read handle when no writer is left (a read returns EOF); OUT on a write
 * handle when the buffer has room; ERR on a write handle whose reader is
 * gone. OUT and HUP never come together.
 * ARM queues the PipePoll on the pipe, in the handler: from then on every
 * change that can concern pp_Events (IN and/or OUT), HUP or ERR does
 * Signal(pp_Task, pp_Signals), and the state returned is taken after the
 * arming, so no change falls between. Several handles and tasks may be armed
 * on one pipe. Signals are hints. DISARM unqueues it; after the reply the
 * handler no longer signals or touches it. Closing the handle disarms what
 * was armed through it. The structure belongs to the caller and must stay
 * valid while armed; pp_Node and pp_Key are the handler's.
 */
#define ACTION_PIPE_POLL         0x50504f4cL /* 'PPOL' */
#define PIPE_POLL_QUERY          0
#define PIPE_POLL_ARM            1
#define PIPE_POLL_DISARM         2
#define PIPE_POLL_IN             0x0001
#define PIPE_POLL_OUT            0x0004
#define PIPE_POLL_ERR            0x0008
#define PIPE_POLL_HUP            0x0010
#define PIPE_POLL_OK             0x80000000UL

struct PipePoll
{
    struct MinNode pp_Node;
    APTR pp_Key;
    struct Task *pp_Task;
    ULONG pp_Signals;
    ULONG pp_Events;
};

#endif /* DOS_PIPE_H */
