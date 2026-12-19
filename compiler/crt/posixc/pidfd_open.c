/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Linux function pidfd_open().
*/

#include <proto/dos.h>
#include <proto/exec.h>
#include <exec/memory.h>

#include <errno.h>
#include <fcntl.h>

#include "__fdesc.h"
#include "__posixc_children.h"

/*****************************************************************************

    NAME */
#include <sys/pidfd.h>

        int pidfd_open(

/*  SYNOPSIS */
        pid_t pid,
        unsigned int flags)

/*  FUNCTION
        Open a descriptor that refers to the child process pid, as on
        Linux. poll() and select() report it readable once the child has
        exited, that is once waitpid(pid, ..., WNOHANG) would return it;
        the exit status is not consumed. Any thread of the program may
        poll it.

    INPUTS
        pid   - a child started with posix_spawn() or posix_spawnp().
        flags - 0 or PIDFD_NONBLOCK (accepted; it has no effect, as the
                descriptor is never read).

    RESULT
        The descriptor, close-on-exec, or -1 with errno set: EINVAL for
        unknown flags or pid <= 0, ESRCH when pid is not such a child,
        ENOMEM, EMFILE.

    NOTES
        Children of vfork() are Exec children of the calling Task, not in
        the program's child list, and cannot be watched this way.
        After the child is reaped the descriptor reports POLLIN | POLLHUP.
        read() returns end of file and write() discards (the descriptor
        is backed by NIL:); Linux fails both with EINVAL.

    SEE ALSO
        poll(), waitpid(), posix_spawn()

    INTERNALS
        __posixc_children.c holds the list and the readiness provider.

******************************************************************************/
{
    struct __posixc_children *children;
    struct __fcb_pidfd *watch = NULL;
    fcb *file = NULL;
    fdesc *desc = NULL;
    BPTR nil = BNULL;
    int fd, error;

    if ((flags & ~PIDFD_NONBLOCK) || pid <= 0)
    {
        errno = EINVAL;
        return -1;
    }
    children = __posixc_children_get(FALSE);
    if (!children || !__posixc_children_listed(children, pid))
    {
        __posixc_children_drop(children);
        errno = ESRCH;
        return -1;
    }
    if (!(watch = AllocVec(sizeof(*watch), MEMF_ANY | MEMF_CLEAR)) ||
        !(file = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(desc = __alloc_fdesc()) ||
        !(nil = Open("NIL:", MODE_OLDFILE)))
    {
        error = ENOMEM;
        goto fail;
    }
    fd = __getfreefdslot(0);
    if (fd < 0)
    {
        error = errno;
        goto fail;
    }
    watch->children = children; /* the reference taken above */
    watch->pid = pid;
    InitSemaphore(&file->io_lock);
    file->handle = nil;
    file->flags = O_RDONLY | (flags & PIDFD_NONBLOCK);
    file->opencount = 1;
    file->privflags = _FCB_PIDFD | _FCB_POLL_PLAIN;
    file->pidfd = watch;
    desc->fcb = file;
    desc->fdflags = FD_CLOEXEC;
    __setfdesc(fd, desc);
    return fd;

fail:
    if (nil)
        Close(nil);
    if (desc)
        __free_fdesc(desc);
    FreeVec(file);
    FreeVec(watch);
    __posixc_children_drop(children);
    errno = error;
    return -1;
} /* pidfd_open() */
