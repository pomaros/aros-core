#ifndef _POSIXC_SYS_PIDFD_H_
#define _POSIXC_SYS_PIDFD_H_

/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Linux header file sys/pidfd.h: a descriptor for a child process.
*/

#include <aros/system.h>
#include <aros/types/pid_t.h>
#include <aros/posixc/fcntl.h>

#define PIDFD_NONBLOCK O_NONBLOCK

__BEGIN_DECLS

int pidfd_open(pid_t pid, unsigned int flags);

__END_DECLS

#endif /* _POSIXC_SYS_PIDFD_H_ */
