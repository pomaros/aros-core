#ifndef _POSIXC_PTY_H_
#define _POSIXC_PTY_H_

/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    BSD pseudo-terminal helpers, declared where GNU declares them.
    openpty() is built on posix_openpt() and its family in <stdlib.h>, over
    the PTY: handler (<dos/tty.h>). login_tty() makes the terminal the
    console of the calling process; AROS has no fork(), so a child gets the
    same with posix_spawn() and POSIX_SPAWN_SETSID. No forkpty().
*/

#include <aros/system.h>
#include <termios.h>
#include <sys/ioctl.h> /* struct winsize */

__BEGIN_DECLS

int openpty(int *, int *, char *, const struct termios *, const struct winsize *);
int login_tty(int);

__END_DECLS

#endif /* _POSIXC_PTY_H_ */
