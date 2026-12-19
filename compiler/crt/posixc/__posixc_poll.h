#ifndef __POSIXC_POLL_H
#define __POSIXC_POLL_H

/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The common readiness wait of poll(), ppoll(), select() and pselect().
*/

#include <exec/types.h>
#include <poll.h>
#include <signal.h>
#include <sys/select.h>

struct _fcb;

/* timeout NULL waits without limit; mask, when not NULL, is the signal mask
   during the wait. errno is set when -1 is returned. */
int __posixc_wait(struct pollfd *fds, nfds_t nfds, const struct timeval *timeout,
                  const sigset_t *mask);
int __posixc_select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
                    const struct timeval *timeout, const sigset_t *mask);
/* read(), write(): whether a call on file can block in its handler (a
   blocking descriptor whose handler answers ACTION_POLL: pipes, consoles),
   and so must first wait for readiness to stay interruptible by signals. */
BOOL __fcb_blocks(struct _fcb *file);
/* That wait, with the descriptor not held: 0 once fd is ready (or no
   longer valid, for the call to find out), -1 with errno set otherwise
   (EINTR: a handler ran). *sigflags gets the __posixc_sig_deliver() flags
   of the signals delivered during the wait. */
int __posixc_io_wait(int fd, short events, int *sigflags);
/* fcntl(F_SETFL): set a PIPE: handle's non-blocking mode. FALSE when the
   handle is not a pipe. Called with the handle's io_lock held. */
BOOL __fcb_set_pipe_nonblock(struct _fcb *file, BOOL nonblock);

#endif /* __POSIXC_POLL_H */
