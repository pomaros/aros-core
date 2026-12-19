#ifndef _POSIXC_POLL_H_
#define _POSIXC_POLL_H_

/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2024 header file poll.h
*/

#include <aros/system.h>
#include <aros/types/sigset_t.h>
#include <aros/types/timespec_s.h>

/* The values of <libraries/fd.h> FD_POLL*, which are Linux's. */
#define POLLIN      0x0001
#define POLLPRI     0x0002
#define POLLOUT     0x0004
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020
#define POLLRDNORM  0x0040
#define POLLRDBAND  0x0080
#define POLLWRNORM  0x0100
#define POLLWRBAND  0x0200

typedef unsigned int nfds_t;

struct pollfd
{
    int   fd;
    short events;
    short revents;
};

__BEGIN_DECLS

int poll(struct pollfd fds[], nfds_t nfds, int timeout);
int ppoll(struct pollfd fds[], nfds_t nfds, const struct timespec *timeout,
          const sigset_t *sigmask);

__END_DECLS

#endif /* _POSIXC_POLL_H_ */
