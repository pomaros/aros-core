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
 * A write that finds the read end closed, before any of it went into the
 * pipe, fails with ERROR_PIPE_BROKEN (EPIPE).
 */
#define ACTION_PIPE_SET_NONBLOCK 0x50534e42L /* 'PSNB' */
#define ERROR_PIPE_WOULD_BLOCK   0x50574f42L /* 'PWOB' */
#define ERROR_PIPE_BROKEN        0x5042524bL /* 'PBRK' */

/* Readiness (poll()/select()): the PIPE: handler answers ACTION_POLL of
 * <dos/poll.h>. IN: the pipe holds data; HUP: a read handle with no writer
 * left; OUT: a write handle with room; ERR: a write handle whose reader is
 * gone. */
#include <dos/poll.h>

#endif /* DOS_PIPE_H */
