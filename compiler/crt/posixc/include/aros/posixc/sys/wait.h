#ifndef _POSIXC_SYS_WAIT_H_
#define _POSIXC_SYS_WAIT_H_

/*
    Copyright © 2002-2012, The AROS Development Team. All rights reserved.
    $Id$

    Desc: POSIX.1-2008 header file sys/wait.h
*/

#include <aros/system.h>

#define WNOHANG         0x00000001
#define WUNTRACED       0x00000002
#define WSTOPPED        WUNTRACED
#define WEXITED         0x00000004
#define WCONTINUED      0x00000008
/* NOTIMPL #define WNOWAIT */

/* The usual Unix encoding: an exit code in bits 8-15, a terminating signal
   in bits 0-6, 0x7f in the low byte for a stopped child, 0xffff for a
   continued one. AROS processes only exit: waitpid() reports
   (code & 0xff) << 8. */
#define WEXITSTATUS(status)     (((status) >> 8) & 0xff)
#define WIFCONTINUED(status)    ((status) == 0xffff)
#define WIFEXITED(status)       (((status) & 0x7f) == 0)
#define WIFSIGNALED(status)     (((status) & 0x7f) != 0 && ((status) & 0x7f) != 0x7f)
#define WIFSTOPPED(status)      (((status) & 0xff) == 0x7f)
#define WSTOPSIG(status)        WEXITSTATUS(status)
#define WTERMSIG(status)        ((status) & 0x7f)
#define WCOREDUMP(status)       ((status) & 0x80)

/* NOTIMPL
typedef enum {
     P_ALL,
     P_PGID,
     P_PID
} idtype_t;
*/

#include <aros/types/id_t.h>
#include <aros/types/pid_t.h>
#include <aros/types/siginfo_t.h>

__BEGIN_DECLS

pid_t wait(int *status);
/* NOTIMPL int    waitid(idtype_t, id_t, siginfo_t *, int); */
pid_t waitpid(pid_t pid, int *status, int options);

__END_DECLS

#endif /* _POSIXC_SYS_WAIT_H_ */
