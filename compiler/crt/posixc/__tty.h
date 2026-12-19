/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Terminal packets (<dos/tty.h>) on a descriptor: what the termios
    functions, ioctl() and the pseudo-terminal functions send to the
    handler of a DOS handle.
*/
#ifndef ___TTY_H
#define ___TTY_H

#include <proto/dos.h>
#include <dos/dosextens.h>
#include <dos/tty.h>
#include <errno.h>

#include "__fdesc.h"

/* The DOS file handle of fd that a terminal packet can go to, or NULL with
   errno set: EBADF for no descriptor, ENOTTY for a directory, a pidfd or a
   handle without a handler (NIL:). */
static inline struct FileHandle *__tty_handle(int fd)
{
    fdesc *desc = __getfdesc(fd);
    struct FileHandle *fh;

    if (!desc || !desc->fcb)
    {
        errno = EBADF;
        return NULL;
    }
    if ((desc->fcb->privflags & (_FCB_ISDIR | _FCB_PIDFD)) || !desc->fcb->handle)
    {
        errno = ENOTTY;
        return NULL;
    }
    fh = BADDR(desc->fcb->handle);
    if (!fh->fh_Type)
    {
        errno = ENOTTY;
        return NULL;
    }
    return fh;
}

/* Sends action to fd's handler: 0, or -1 with errno set (ENOTTY when the
   handler knows no such packet). *res2 receives Res2 when not NULL. */
static inline int __tty_packet(int fd, LONG action, SIPTR arg2, SIPTR arg3, SIPTR *res2)
{
    struct FileHandle *fh = __tty_handle(fd);
    SIPTR res1;
    LONG err;

    if (!fh)
        return -1;
    res1 = DoPkt(fh->fh_Type, action, fh->fh_Arg1, arg2, arg3, 0, 0);
    err = IoErr();
    if (res2)
        *res2 = err;
    if (res1 == DOSFALSE)
    {
        switch (err)
        {
        case ERROR_ACTION_NOT_KNOWN:
        case ERROR_NOT_IMPLEMENTED:
            errno = ENOTTY;
            break;
        case ERROR_OBJECT_WRONG_TYPE:
        case ERROR_BAD_NUMBER:
            errno = EINVAL;
            break;
        default:
            errno = err ? __stdc_ioerr2errno(err) : EIO;
            break;
        }
        return -1;
    }
    return 0;
}

/* The pseudo-terminal fd belongs to: 0 and *info, or -1 with errno set
   (ENOTTY for anything else, a CON: window included). */
static inline int __tty_info(int fd, struct TTYInfo *info)
{
    return __tty_packet(fd, ACTION_TTY_INFO, (SIPTR)info, 0, NULL);
}

/* Room for any terminal name: "/dev/pts/" and ten digits */
#define __TTY_NAME_MAX 24

/* The name of a pseudo-terminal's slave in the caller's path convention:
   /dev/pts/<unit> when Unix paths are on, PTY:<unit> otherwise. */
static inline void __tty_slave_name(char *buf, LONG unit, int unix_paths)
{
    const char *prefix = unix_paths ? "/dev/pts/" : "PTY:";
    char digits[12];
    int n = 0;

    while (*prefix)
        *buf++ = *prefix++;
    do
    {
        digits[n++] = '0' + unit % 10;
        unit /= 10;
    } while (unit);
    while (n)
        *buf++ = digits[--n];
    *buf = 0;
}

/* The terminal on fd becomes the console (pr_ConsoleTask: Open("*"),
   CONSOLE:, /dev/tty) of the calling process, and the calling task the one
   its break keys and signals reach: TIOCSCTTY, login_tty(),
   POSIX_SPAWN_SETSID. With
   fd not a terminal, the process is left without a console when detach
   is set (setsid() semantics), else -1 with errno ENOTTY. */
static inline int __tty_attach(int fd, BOOL detach)
{
    struct Task *self = FindTask(NULL);
    struct FileHandle *fh;
    fdesc *desc = __getfdesc(fd);

    if (self->tc_Node.ln_Type != NT_PROCESS)
    {
        errno = EPERM;
        return -1;
    }
    if (!desc || !desc->fcb || (desc->fcb->privflags & (_FCB_ISDIR | _FCB_PIDFD))
        || !desc->fcb->handle || !IsInteractive(desc->fcb->handle)
        || !((struct FileHandle *)BADDR(desc->fcb->handle))->fh_Type)
    {
        if (detach)
        {
            SetConsoleTask(NULL);
            return 0;
        }
        errno = desc ? ENOTTY : EBADF;
        return -1;
    }
    fh = BADDR(desc->fcb->handle);
    SetConsoleTask(fh->fh_Type);
    DoPkt(fh->fh_Type, ACTION_CHANGE_SIGNAL, fh->fh_Arg1, (SIPTR)self, 0, 0, 0);
    /* Its signals (SIGHUP, SIGWINCH...) come as breaks this task's posixc
       asks the terminal about, while this handle stays open. A console
       without terminal packets ignores it. */
    DoPkt(fh->fh_Type, ACTION_TTY_SETPOSIX, fh->fh_Arg1, 0, 0, 0, 0);
    return 0;
}

#endif /* ___TTY_H */
