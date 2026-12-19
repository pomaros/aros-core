#ifndef _POSIXC_SYS_EVENTFD_H_
#define _POSIXC_SYS_EVENTFD_H_

/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Linux header file sys/eventfd.h: an event counter descriptor.
*/

#include <aros/system.h>
#include <aros/posixc/fcntl.h>
#include <stdint.h>

#define EFD_SEMAPHORE 0x1
#define EFD_CLOEXEC   O_CLOEXEC
#define EFD_NONBLOCK  O_NONBLOCK

typedef uint64_t eventfd_t;

__BEGIN_DECLS

int eventfd(unsigned int initval, int flags);
int eventfd_read(int fd, eventfd_t *value);
int eventfd_write(int fd, eventfd_t value);

__END_DECLS

#endif /* _POSIXC_SYS_EVENTFD_H_ */
