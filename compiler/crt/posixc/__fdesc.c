/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    File descriptor handling internals.
*/

#include <aros/debug.h>

#include LC_LIBDEFS_FILE

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/stdio.h>
#include <aros/symbolsets.h>
#include <libraries/fd.h>
#include <proto/fd.h>

#include <string.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>

#include "__fdesc.h"
#include "__stdio.h"
#include "__fd_namespace.h"
#include "__cwd_runtime.h"
#include "__reclock.h"
#include "__dos64.h"
#include "__upath.h"
#include "__posixc_children.h"
#include "__posixc_poll.h"
#include "__dl.h"

static struct __fd_namespace *__fd_space(struct PosixCIntBase *base)
{
    /* A synchronous vfork proxy borrows the live child until final ack.
       Ordinary workers own their namespace reference, never the creator base. */
    if ((base->flags & PRETEND_CHILD) && base->fd_owner)
        return base->fd_owner->fd_namespace;
    return base->fd_namespace;
}

struct __fd_namespace *__fd_namespace_current(void)
{
    return __fd_space(__cwd_runtime_base());
}

#include <sys/stat.h>

ULONG prot_u2a(mode_t protect);

static int __fdlib_available(struct PosixCIntBase *PosixCBase)
{
    struct __fd_namespace *space = __fd_space(PosixCBase);
    int available;
    if (!space)
        return FALSE;
    ObtainSemaphore(&space->guard);
    if (!space->registry_tried)
    {
        space->registry = OpenLibrary("fd.library", 51);
        space->registry_tried = TRUE;
    }
    available = space->registry != NULL;
    ReleaseSemaphore(&space->guard);
    return available;
}

/*
    errno is the calling thread's (__stdc_geterrnoptr()), which need not be
    the errno of the stdc base this posixc base holds. While the library is
    being opened StdCBase is not set yet and errno cannot be reached.
*/
static void __set_errno(struct PosixCIntBase *PosixCBase, int enval)
{
    if (((struct PosixCBase *)PosixCBase)->StdCBase) {
        errno = enval;
    }
}

#define FD_SLOTS(base) (__fd_space(base)->slots)
#define FD_ARRAY(base) (__fd_space(base)->array)
#define FD_LOCK(base)   ObtainSemaphore(&__fd_space(base)->guard)
#define FD_UNLOCK(base) ReleaseSemaphore(&__fd_space(base)->guard)

void __fdesc_lock(void)
{
    struct PosixCIntBase *base =
        __cwd_runtime_base();
    FD_LOCK(base);
}

void __fdesc_unlock(void)
{
    struct PosixCIntBase *base =
        __cwd_runtime_base();
    FD_UNLOCK(base);
}

/* Held in a slot of the table from __getfdslot() until __setfdesc(): the
   number is taken but has no descriptor yet. Numbers that are not reserved
   in fd.library (0..2, and all of them without fd.library) have no other
   record that they are taken. */
static fdesc __fd_reserved;
#define FD_RESERVED (&__fd_reserved)
/* The same for a number another subsystem holds in fd.library: the slot
   holds no reference there, and its descriptor will be local to this table
   (fdesc.fdlocal). */
static fdesc __fd_reserved_local;
#define FD_RESERVED_LOCAL (&__fd_reserved_local)

static inline BOOL __fd_slot_is_reserved(const fdesc *desc)
{
    return desc == FD_RESERVED || desc == FD_RESERVED_LOCAL;
}

/* Does the slot hold no fd.library reference of its own? */
static inline BOOL __fd_slot_is_local(const fdesc *desc)
{
    return desc == FD_RESERVED_LOCAL
        || (desc && desc != FD_RESERVED && desc->fdlocal);
}

/* TODO: Add locking to make filedesc usage thread safe
   Using vfork()+exec*() filedescriptors may be shared between different
   tasks. Only one DOS file handle is used between shared file descriptors.
   DOS file handles are not thread safe so we should add it here to make it
   thread safe.
   Possible implementation should look carefully at performance impact.
*/

int __getfdslots(void)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    return FD_SLOTS(PosixCBase);
}

fdesc *__getfdesc(register int fd)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    fdesc *local;

    /* Read the slot count and array entry atomically w.r.t. a grow. */
    FD_LOCK(PosixCBase);
    local = ((FD_SLOTS(PosixCBase)>fd) && (fd>=0)) ?
                FD_ARRAY(PosixCBase)[fd] : NULL;
    FD_UNLOCK(PosixCBase);

    if (__fd_slot_is_reserved(local))
        local = NULL;

    /* Standard streams (0..2) are always process-local. */
    if (fd >= 0 && fd <= STDERR_FILENO)
        return local;

    /* For fd > 2 fd.library is the authority on descriptor ownership.  If it
       says this number is owned by another subsystem (e.g. a bsdsocket
       socket) or is free, any local fd_array entry is stale - the descriptor
       is not a posixc file.  Returning NULL lets the caller dispatch through
       the owner's hooks instead of acting on a wrong file. */
    if (fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = __fd_space(PosixCBase)->registry;
        /* A descriptor that was put on a number another subsystem holds
           (see __getfdslot()) is this table's meaning of the number. */
        if (!(local && local->fdlocal) && FD_GetOwner(fd) != FD_OWNER_POSIXC)
            return NULL;
    }

    return local;
}

fcb *__holdfcb(int fd, int *error)
{
    fdesc *descriptor;
    fcb *file = NULL;

    *error = 0;
    __fdesc_lock();
    descriptor = __getfdesc(fd);
    if (descriptor)
    {
        if (__fcb_retain(descriptor->fcb))
            file = descriptor->fcb;
        else
            *error = EOVERFLOW;
    }
    __fdesc_unlock();
    return file;
}

/* Record a reference of the calling task's current operation. Each store
   is ordered so that a task frozen between two of them (see fcb_holds) leaves
   at most a reference unrecorded, never one recorded twice or freed. */
static void record_hold(struct PosixCIntBase *base, fcb *file)
{
    ULONG count = base->fcb_holds_count;

    if (count == base->fcb_holds_size)
    {
        ULONG size = count ? count * 2 : 4;
        fcb **grown = AllocVec(size * sizeof(*grown), MEMF_PUBLIC);
        fcb **old = base->fcb_holds;

        if (!grown)
            return; /* the reference is still given back by __fcb_put() */
        if (count)
            CopyMem(old, grown, count * sizeof(*grown));
        __atomic_store_n(&base->fcb_holds, grown, __ATOMIC_RELEASE);
        base->fcb_holds_size = size;
        FreeVec(old);
    }
    base->fcb_holds[count] = file;
    __atomic_store_n(&base->fcb_holds_count, count + 1, __ATOMIC_RELEASE);
}

fcb *__fcb_hold(int fd, int *error)
{
    fcb *file = __holdfcb(fd, error);

    if (file)
        record_hold(__cwd_runtime_base(), file);
    return file;
}

void __fcb_put(fcb *file)
{
    struct PosixCIntBase *base = __cwd_runtime_base();
    ULONG i, count = base->fcb_holds_count;

    for (i = count; i-- > 0;)
    {
        if (base->fcb_holds[i] == file)
        {
            fcb *last = base->fcb_holds[count - 1];

            __atomic_store_n(&base->fcb_holds_count, count - 1, __ATOMIC_RELEASE);
            base->fcb_holds[i] = last;
            break;
        }
    }
    __releasefcb(file);
}

/* The handler's side of a handle whose FileHandle another task is inside:
   a task frozen in a transfer (an operation holds io_lock to its end). DOS
   Close() would wait forever for that task's buffered flush, or free the
   buffer a read it left with the handler fills. End the handler's open
   only, which answers or drops that task's requests and releases what the
   open holds; the FileHandle stays allocated with the frozen task. */
static void end_open(BPTR handle)
{
    struct FileHandle *fh = BADDR(handle);

    if (fh->fh_Type)
        DoPkt(fh->fh_Type, ACTION_END, fh->fh_Arg1, 0, 0, 0, 0);
}

void __releasefcb(fcb *file)
{
    if (__fcb_release(file))
        return;
    /* No descriptor or retained operation can use this block now. Record-lock
       metadata and the native handle each have one final disposal point. */
    __posixc_reclock_release_file(file);
    __flock_release(file);
    if (file->pidfd)
    {
        __posixc_children_drop(file->pidfd->children);
        FreeVec(file->pidfd);
    }
    if (file->handle && !(file->privflags & _FCB_DONTCLOSE_FH))
    {
        if (file->privflags & _FCB_ISDIR)
            UnLock(file->handle);
        else if (!AttemptSemaphore(&file->io_lock))
        {
            /* Only a task with no reference of its own is still inside
               (stdio, which holds io_lock alone), and with this reference
               gone none can be live: it is frozen for good. It owns or
               awaits io_lock in this block, which therefore stays too. */
            end_open(file->handle);
            return;
        }
        else
        {
            char *datename = NULL;

            /* The date that utimes() set while the file was open */
            if (file->closedate != NULL
                && (datename = AllocVec(1024, MEMF_ANY)) != NULL
                && !NameFromFH(file->handle, datename, 1024))
            {
                FreeVec(datename);
                datename = NULL;
            }

            ReleaseSemaphore(&file->io_lock);
            Close(file->handle);

            if (datename != NULL)
            {
                SetFileDate(datename, file->closedate);
                FreeVec(datename);
            }
        }
    }
    FreeVec(file->closedate);
    FreeVec(file);
}

const struct fd_hooks *__getfdhooks(int fd, APTR *datap)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    struct Library *FDBase;
    fd_owner_t owner;
    const struct fd_hooks *hooks;

    if (fd < 0 || !__fdlib_available(PosixCBase))
        return NULL;

    FDBase = __fd_space(PosixCBase)->registry;

    /* A plain posixc file descriptor is served from the local fd array; only
       descriptors owned by another subsystem (e.g. bsdsocket sockets) are
       dispatched through their registered hooks. */
    owner = FD_GetOwner(fd);
    hooks = (owner == FD_OWNER_NONE || owner == FD_OWNER_POSIXC)
              ? NULL : FD_GetOwnerHooks(owner);
    if (owner == FD_OWNER_NONE || owner == FD_OWNER_POSIXC)
        return NULL;

    if (hooks && datap)
        *datap = FD_GetData(fd);

    return hooks;
}

void __setfdesc(register int fd, fdesc *desc)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    /* FIXME: Check if fd is in valid range... */
    if (fd < 0)
        return;

    /* Publish the slot pointer under the table guard so a concurrent grow
       (which reallocates the array) cannot write into a stale array. */
    fdesc *old;

    FD_LOCK(PosixCBase);
    old = FD_ARRAY(PosixCBase)[fd];
    /* A slot on a number another subsystem holds took no reference (see
       __getfdslot()): its descriptor is local to this table. Marked before
       the descriptor can be found, or a lookup in between would take the
       number for the other subsystem's. */
    if (desc && old == FD_RESERVED_LOCAL)
        desc->fdlocal = 1;
    FD_ARRAY(PosixCBase)[fd] = desc;
    FD_UNLOCK(PosixCBase);

    /* Standard streams (0..2) are inherited DOS handles kept process-local;
       they are never published in fd.library, whose descriptor numbers are
       system-wide.  Publishing them there would collide with the stdio of
       other processes (and with sockets allocated by bsdsocket.library). */
    if (fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = __fd_space(PosixCBase)->registry;
        /* Publishing needs nothing: the slot's reference was taken by
           __getfdslot(). The registry data stays NULL, as a number may be
           shared with other tables (FD_Retain()). Clearing releases it,
           unless the slot was local and held none. */
        if (!desc && !__fd_slot_is_local(old))
            FD_Free(fd, FD_OWNER_POSIXC);
    }
}

int __getfirstfd(register int startfd)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    FD_LOCK(PosixCBase);
    struct Library *FDBase =
        __fdlib_available(PosixCBase) ? __fd_space(PosixCBase)->registry : NULL;

    while (startfd >= 0 && startfd < INT_MAX &&
           ((startfd < FD_SLOTS(PosixCBase) && FD_ARRAY(PosixCBase)[startfd]) ||
            (FDBase && FD_Check(startfd) != 0)))
        startfd++;

    FD_UNLOCK(PosixCBase);
    return startfd;
}

/* held: the caller already holds this number's reference (__dupfd()) */
static int __getfdslot_from(int wanted_fd, int startfd, BOOL held)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    const BOOL first_free = wanted_fd == __FD_FIRSTFREE;
    BOOL local = FALSE;
    LONG error;

    /* Hold the table guard across the grow/close below: the realloc+free
       must not run while another Task is indexing the array. close() and
       the FreePooled path re-enter under the same Task, which the
       recursive SignalSemaphore permits. */
    FD_LOCK(PosixCBase);

select_slot:
    if (first_free)
        wanted_fd = __getfirstfd(startfd);

    if (wanted_fd == INT_MAX)
    {
        FD_UNLOCK(PosixCBase);
        __set_errno(PosixCBase, EMFILE);
        return -1;
    }

    if (wanted_fd>=FD_SLOTS(PosixCBase))
    {
        void *tmp;

        /* Table storage outlives any runtime's private pool. OpenLib may
           reach this before a C runtime exists, so use Exec's zeroed heap. */
        tmp = AllocVec((wanted_fd+1)*sizeof(fdesc *), MEMF_PUBLIC | MEMF_CLEAR);

        if (!tmp) {
            FD_UNLOCK(PosixCBase);
            __set_errno(PosixCBase, ENOMEM);
            return -1;
        }

        if (FD_ARRAY(PosixCBase))
        {
            size_t size = FD_SLOTS(PosixCBase)*sizeof(fdesc *);
            CopyMem(FD_ARRAY(PosixCBase), tmp, size);
            FreeVec(FD_ARRAY(PosixCBase));
        }

        FD_ARRAY(PosixCBase) = tmp;
        FD_SLOTS(PosixCBase) = wanted_fd+1;
    }
    else if (wanted_fd < 0)
    {
        FD_UNLOCK(PosixCBase);
        __set_errno(PosixCBase, EINVAL);
        return -1;
    }
    else if (__fd_slot_is_reserved(FD_ARRAY(PosixCBase)[wanted_fd]))
    {
        /* Another Task is opening this number */
        FD_UNLOCK(PosixCBase);
        __set_errno(PosixCBase, EBUSY);
        return -1;
    }
    else if (FD_ARRAY(PosixCBase)[wanted_fd])
    {
        /* The slot is grown above for an out-of-range wanted_fd (which is
           empty, so nothing is closed if that allocation fails); only an
           in-range, occupied slot is closed here.  The FD_Reserve() below then
           re-claims the very fd just freed, which does not realistically fail -
           so dup2()/open() do not lose wanted_fd on the common failure paths.
           A strictly-atomic guarantee would require splitting close() into
           "close file" + "release fd" to retain the reservation across the
           swap; see CRT_REVIEW.md (dup2 ENOMEM edge). */
        close(wanted_fd);
    }

    /* Still under the lock: until the number is reserved, __getfirstfd() in
       another Task would pick it too. */

    /* Standard streams (0..2) stay process-local; do not reserve their
       numbers in the system-wide fd.library table (see __setfdesc()). */
    if (!held && wanted_fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = __fd_space(PosixCBase)->registry;
        /* The slot takes one reference of its own. A vfork() or
           posix_spawn() child inherits the parent's descriptor table
           (__copy_fdarray), and dup2() may name a number another table still
           holds: such a number is already reserved system-wide as
           FD_OWNER_POSIXC, and reserving it again fails.  This table takes a
           reference of its own on the reservation instead, which its close()
           gives back: the number stays reserved for the other table until
           that one closes it too. */
        for (;;) {
            fd_owner_t owner;

            error = FD_Reserve(wanted_fd, FD_OWNER_POSIXC, NULL);
            if (error != EBUSY)
                break;

            if (first_free) {
                /* The guard protects our table only. A socket, an event or
                   another POSIX table can win the number after FD_Check().
                   A fresh open must never share that winner's number.
                   No local descriptor has been published or closed here. */
                startfd = wanted_fd + 1;
                goto select_slot;
            }

            /* The number can be released, or change owner, between any two
               of these calls: each answer is acted on by itself. */
            owner = FD_GetOwner(wanted_fd);
            if (owner == FD_OWNER_NONE)
                continue;   /* released in between: reserve it */

            if (owner != FD_OWNER_POSIXC) {
                /* fd.library numbers are system-wide. A number held there
                   by another subsystem is as a rule a socket of another
                   process, which must not stop this process from using the
                   number: dup2() and the shell's "exec 5>file" name their
                   target. The descriptor then lives in this table only
                   (fdesc.fdlocal, set in __setfdesc()), and the slot holds
                   no reference. */
                error = 0;
                local = TRUE;
                break;
            }

            error = FD_Retain(wanted_fd, FD_OWNER_POSIXC);
            if (error != EBADF)
                break;
            /* the other table released the number in between: reserve it */
        }
        if (error) {
            FD_UNLOCK(PosixCBase);
            __set_errno(PosixCBase, error);
            return -1;
        }
    }

    FD_ARRAY(PosixCBase)[wanted_fd] = local ? FD_RESERVED_LOCAL : FD_RESERVED;

    FD_UNLOCK(PosixCBase);
    return wanted_fd;
}

int __getfdslot(int wanted_fd)
{
    return __getfdslot_from(wanted_fd, 0, FALSE);
}

int __getfreefdslot(int startfd)
{
    return __getfdslot_from(__FD_FIRSTFREE, startfd, FALSE);
}

/* Duplicate and publish a local file descriptor with its initial flags in
   one table transaction. FD_Alloc claims a fresh global number before the
   local array is grown; no occupied descriptor is closed or replaced. */
int __dupfd(int oldfd, int minimum, int flags)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    fdesc *old, *copy;
    int slot, result = -1, reserved = 0, retained = 0;
    LONG error = 0;
    struct Library *FDBase = NULL;
    if (minimum < 0 || minimum == INT_MAX || (flags & ~FD_CLOEXEC)) {
        __set_errno(PosixCBase, EINVAL);
        return -1;
    }
    FD_LOCK(PosixCBase);
    old = __getfdesc(oldfd);
    if (!old) { error = EBADF; goto done; }
    copy = __alloc_fdesc();
    if (!copy) { error = ENOMEM; goto done; }
    /* The table lock covers the slot; the reference is atomic. io_lock is
       not taken: a read in progress on the description may hold it while
       it waits, and dup() must not wait for that read (nor hold the table
       meanwhile). */
    if (!__fcb_retain(old->fcb)) {
        error = EOVERFLOW;
        goto free_copy;
    }
    retained = 1;
    slot = __getfirstfd(minimum);
    if (slot > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        LONG allocated;
        FDBase = __fd_space(PosixCBase)->registry;
        for (;;) {
            if (slot == INT_MAX) { error = EMFILE; goto free_copy; }
            error = FD_Alloc(slot, FD_OWNER_POSIXC, NULL, &allocated);
            if (error) goto free_copy;
            slot = allocated;
            /* The global search may have skipped ahead to a number
               still present locally. Never close that entry with the
               new reservation in place. */
            if (slot >= FD_SLOTS(PosixCBase) || !FD_ARRAY(PosixCBase)[slot])
                break;
            FD_Free(slot, FD_OWNER_POSIXC);
            slot = __getfirstfd(slot + 1);
        }
        reserved = 1;
    }
    if (slot == INT_MAX || __getfdslot_from(slot, 0, reserved) < 0) {
        error = ENOMEM;
        if (reserved) FD_Free(slot, FD_OWNER_POSIXC);
        goto free_copy;
    }
    copy->fcb = old->fcb;
    copy->fdflags = flags;
    __setfdesc(slot, copy);
    result = slot;
    goto done;
free_copy:
    if (retained) __releasefcb(old->fcb);
    __free_fdesc(copy);
done:
    FD_UNLOCK(PosixCBase);
    if (error) __set_errno(PosixCBase, error);
    return result;
}

LONG __oflags2amode(int flags)
{
    LONG openmode = -1;

    /* filter out invalid modes */
    switch (flags & (O_CREAT|O_TRUNC|O_EXCL))
    {
        case O_EXCL:
        case O_EXCL|O_TRUNC:
            return -1;
    }

    /* Sorted in 'trumping' order. Ie if
     * O_WRITE is on, that overrides O_READ.
     * Similarly, O_CREAT overrides O_WRITE.
     */
    if (flags & O_RDONLY)
        openmode = MODE_OLDFILE;
    if (flags & O_WRONLY)
        openmode = MODE_OLDFILE;
    if (flags & O_RDWR)
        openmode = MODE_OLDFILE;
    if (flags & O_READ)
        openmode = MODE_OLDFILE;
    if (flags & O_WRITE)
        openmode = MODE_READWRITE;
    if (flags & O_CREAT)
        /* Handled later */;
    if (flags & O_APPEND)
        /* Handled later */;
    if (flags & O_TRUNC)
        /* Handled later */;
    if (flags & O_EXEC)
        /* Ignored */;
    if (flags & O_NONBLOCK)
        /* Ignored */;

    return openmode;
}

int __open(int wanted_fd, const char *pathname, int flags, int mode)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    POSIXC_CWD_SCOPE_OR_RETURN(-1);

    BPTR fh = BNULL, lock = BNULL;
    fdesc *currdesc = NULL;
    int reserved_fd = 0;
    fcb *cblock = NULL;
    struct FileInfoBlock *fib = NULL;
    LONG  openmode = __oflags2amode(flags);

    if (PosixCBase->doupath && pathname[0] == '\0')
    {
        /* On *nix "" is not really a valid file name.  */
        __set_errno(PosixCBase, ENOENT);
        return -1;
    }

    pathname = __path_u2a(pathname);
    if (!pathname) return -1;

    D(bug("__open: entering, wanted fd = %d, path = %s, flags = %d, mode = %d\n", wanted_fd, pathname, flags, mode));

    if (openmode == -1)
    {
        __set_errno(PosixCBase, EINVAL);
        D(bug( "__open: bad mode, exiting with error EINVAL\n"));
        return -1;
    }

    cblock = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR);
    if (!cblock) { D(bug("__open: no memory [1]\n")); goto err; }
    InitSemaphore(&cblock->io_lock);
    currdesc = __alloc_fdesc();
    if (!currdesc) { D(bug("__open: no memory [2]\n")); goto err; }
    currdesc->fdflags = 0;
    currdesc->fcb = cblock;

    wanted_fd = __getfdslot(wanted_fd);
    if (wanted_fd == -1) { D(bug("__open: no free fd\n")); goto err; }
    reserved_fd = 1;

    /*
     * An existing file opened to be read is the common case, and one packet
     * answers it: a handler refuses to open a directory as a file. The
     * steps below (is it a file system, lock, examine, unlock, open) look
     * the name up twice; they remain for everything else, and say what a
     * refused open was.
     */
    if (openmode == MODE_OLDFILE
        && !(flags & (O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_DIRECTORY)))
    {
        fh = Open((char *)pathname, MODE_OLDFILE);
        if (fh)
            goto opened;
        if (IoErr() == ERROR_OBJECT_NOT_FOUND || IoErr() == ERROR_DIR_NOT_FOUND)
        {
            __set_errno(PosixCBase, ENOENT);
            goto err;
        }
    }

    /*
     * In case of file system, test existance of file. Non-file system handlers (i.e CON:)
     * support opening a file while not supporting locking.
     */
    /* (handlers differ in how they say yes: DOSTRUE, or just non-zero) */
    if(IsFileSystem(pathname) != DOSFALSE)
    {
        lock = Lock((char *)pathname, SHARED_LOCK);
        if (!lock)
        {
            if (IoErr() == ERROR_OBJECT_WRONG_TYPE)
            {
                /*
                   Needed for sfs file system which reports this error number on a
                   Lock aaa/bbb/ccc with bbb being a file instead of a directory.
                */
                __set_errno(PosixCBase, ENOTDIR);
                goto err;
            }

            if
            (
                (IoErr() != ERROR_OBJECT_NOT_FOUND) ||
                /* If the file doesn't exist and the flag O_CREAT is not set return an error */
                (IoErr() == ERROR_OBJECT_NOT_FOUND && !(flags & O_CREAT))
            )
            {
                __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
                goto err;
            }
        }
        else
        {
            /* If the file exists, but O_EXCL is set, then return an error */
            if (flags & O_EXCL)
            {
                __set_errno(PosixCBase, EEXIST);
                goto err;
            }

            fib = AllocDosObject(DOS_FIB, NULL);
            if (!fib)
            {
                __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
               goto err;
            }

            if (!Examine(lock, fib))
            {
                /*
                    The filesystem in which the file resides doesn't support
                    the EXAMINE action. It might be broken or might also not
                    be a filesystem at all. So let's assume the file is not a
                    diretory.
               */
               fib->fib_DirEntryType = 0;
            }

            /* FIXME: implement softlink handling */

            /* Check if it's a directory or a softlink.
               Softlinks are not handled yet, though */
            if (fib->fib_DirEntryType > 0)
            {
                /* A directory cannot be opened for writing */
                if (openmode != MODE_OLDFILE)
                {
                    __set_errno(PosixCBase, EISDIR);
                    goto err;
                }

                fh = lock;
                FreeDosObject(DOS_FIB, fib);
                currdesc->fcb->privflags |= _FCB_ISDIR;

                goto success;
            }
            FreeDosObject(DOS_FIB, fib);
            fib = NULL;
        }
    }

    /* O_DIRECTORY: only an existing directory may be opened */
    if (flags & O_DIRECTORY)
    {
        __set_errno(PosixCBase, lock ? ENOTDIR : ENOENT);
        goto err;
    }

    /* the file exists and it's not a directory or the file doesn't exist */

    if (lock)
    {
        UnLock(lock);
        lock = BNULL;
    }
    else
    {
        /* Handle O_CREAT (creates the file only if it does not exist) */
        if (flags & O_CREAT)
        {
            BPTR tmp = Open((char *)pathname, MODE_NEWFILE);
            if (tmp != BNULL)
            {
                Close(tmp);
                /* The new file gets the permissions asked for, less the
                   umask - not the execute bit a new AmigaDOS file has. A
                   mode without owner write is left alone: the file is
                   opened for writing right below. */
                if ((mode & ~PosixCBase->umask) & S_IWUSR)
                    SetProtection((char *)pathname,
                                  prot_u2a(mode & ~PosixCBase->umask & 07777));
            }
            /* File is closed as O_CREAT does not define access
             * mode. This is handled by R/W modes.
             */
        }
    }

    if (!(fh = Open((char *)pathname, openmode)))
    {
        ULONG ioerr = IoErr();
        D(bug("__open: Open ioerr=%d\n", ioerr));
        __set_errno(PosixCBase, __stdc_ioerr2errno(ioerr));
        goto err;
    }

opened:
    /* Allow opening NIL: (/dev/null) regardless of additional flags/modes */
    if (!strcasecmp(pathname, "NIL:"))
        goto success;

    /* Handle O_TRUNC */
    if ((flags & O_TRUNC) && (flags & (O_RDWR | O_WRONLY)))
    {
        if(SetFileSize(fh, 0, OFFSET_BEGINNING) != 0)
        {
            ULONG ioerr = IoErr();
            /* Ignore error if ACTION_SET_FILE_SIZE is not implemented */
            if(ioerr != ERROR_NOT_IMPLEMENTED &&
               ioerr != ERROR_ACTION_NOT_KNOWN)
            {
                D(bug("__open: SetFileSize ioerr=%d\n", ioerr));
                __set_errno(PosixCBase, __stdc_ioerr2errno(ioerr));
                goto err;
            }
        }
    }

    /* Handle O_APPEND */
    if ((flags & O_APPEND) && (flags & (O_RDWR | O_WRONLY)))
    {
        if(Seek(fh, 0, OFFSET_END) != 0) {
            __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
            goto err;
        }
    }


success:
    currdesc->fcb->handle    = fh;
    currdesc->fcb->flags     = flags;
    currdesc->fcb->opencount = 1;
    if (flags & O_CLOEXEC)
        currdesc->fdflags |= FD_CLOEXEC;

    /* Detect 64-bit filesystem support once, and cache it in the fcb */
    if (!(currdesc->fcb->privflags & _FCB_ISDIR))
        __dos64_probe(currdesc->fcb);

    __setfdesc(wanted_fd, currdesc);

    D(bug("__open: exiting fd=%d\n", wanted_fd));

    return wanted_fd;

err:
    if (fib) FreeDosObject(DOS_FIB, fib);
    FreeVec(cblock);
    if (currdesc) __free_fdesc(currdesc);
    if (fh && fh != lock) Close(fh);
    if (lock) UnLock(lock);
    if (reserved_fd)
        __setfdesc(wanted_fd, NULL);

    D(bug("__open: exiting with error %d\n", errno ));

    return -1;
}

fdesc *__alloc_fdesc(void)
{
    return AllocVec(sizeof(fdesc), MEMF_PUBLIC | MEMF_CLEAR);
}

void __free_fdesc(fdesc *desc)
{
    FreeVec(desc);
}

static void dispose_descriptor(fdesc *desc, struct Library *FDBase, int fd)
{
    /* No runtime or operation can access this table after final release.
       Existing POSIX reservations have no operation hooks; foreign descriptor
       dispatch remains independently leased by __fdhook. */
    /* The slot holds one reference (__getfdslot()); release exactly it.
       Another table sharing the number keeps its own. */
    if (fd > STDERR_FILENO && FDBase && !__fd_slot_is_local(desc)
        && FD_GetOwner(fd) == FD_OWNER_POSIXC)
        FD_Free(fd, FD_OWNER_POSIXC);
    if (!__fd_slot_is_reserved(desc))
    {
        if (desc->fcb) __releasefcb(desc->fcb);
        __free_fdesc(desc);
    }
}

struct __fd_namespace *__fd_namespace_capture(void)
{
    struct __fd_namespace *space = __fd_namespace_current();
    return __fd_namespace_retain(space) ? space : NULL;
}

static void finalize_namespace(struct __fd_namespace *space)
{
    /* A frozen thread may be inside a mapping: a buffer a handler is still
       to fill, its own stack. */
    if (!space->frozen_threads)
        __posixc_mman_release_namespace(space);
    __posixc_reclock_release_namespace(space);
    __posixc_children_release_namespace(space);
    __posixc_sig_release_namespace(space);
    __dl_release_namespace(space);
    /* The sockets and event counters it left open. Its own files go with
       the table. */
    if (space->program)
    {
        struct Library *FDBase = space->registry;
        FD_EndProgram(space->program);
    }
}

void __fd_namespace_drop(struct __fd_namespace *space)
{
    __fd_namespace_release(space, dispose_descriptor, finalize_namespace);
}

/* The handle of a standard stream is about to change: forget what poll()
   learnt about the old one. A wait armed on the old handle keeps what it
   needs to disarm in its own request (__posixc_poll.c). */
static void forget_handle(fcb *fcb)
{
    __atomic_and_fetch(&fcb->privflags, ~_FCB_POLL_MASK, __ATOMIC_RELAXED);
}

static void stderrlogic(struct Process *me, fcb *fcb)
{
    forget_handle(fcb);
    if ((fcb->handle != BNULL) && !(fcb->privflags & _FCB_DONTCLOSE_FH))
        Close(fcb->handle);
    if (me->pr_CES != BNULL)
    {
        fcb->handle = me->pr_CES;
        fcb->privflags |= _FCB_DONTCLOSE_FH;
    }
    else
    {
        fcb->handle = Open("NIL:", MODE_OLDFILE);
        fcb->privflags &= ~_FCB_DONTCLOSE_FH;
    }
    /* stderr is expected to be unbuffered for POSIX. */
    SetVBuf(fcb->handle, NULL, BUF_NONE, -1);
}

/* FIXME: perhaps this has to be handled in a different way...  */
int __init_stdfiles(struct PosixCIntBase *PosixCBase)
{
    struct Process *me;
    fcb *infcb = NULL, *outfcb = NULL, *errfcb = NULL;
    fdesc *indesc=NULL, *outdesc=NULL, *errdesc=NULL;
    int res = __getfdslot(2);

    if
    (
        res == -1                           ||
        !(infcb  = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(indesc  = __alloc_fdesc()) ||
        !(outfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(outdesc = __alloc_fdesc()) ||
        !(errfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(errdesc = __alloc_fdesc())
    )
    {
        FreeVec(infcb);
        if(indesc)
            __free_fdesc(indesc);
        FreeVec(outfcb);
        if(outdesc)
            __free_fdesc(outdesc);
        FreeVec(errfcb);
        if(errdesc)
            __free_fdesc(errdesc);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }

    me = (struct Process *)FindTask (NULL);

    infcb->handle = Input();
    InitSemaphore(&infcb->io_lock);
    InitSemaphore(&outfcb->io_lock);
    InitSemaphore(&errfcb->io_lock);

    infcb->flags  = O_RDONLY;
    infcb->opencount = 1;
    /* Remove (remaining) command line args on first read */
    infcb->privflags = _FCB_FLUSHONREAD;
    infcb->privflags |= _FCB_DONTCLOSE_FH;
    indesc->fcb = infcb;
    indesc->fdflags = 0;
    D(bug("[__init_stdfiles]Input(): %p, infcb->handle: %p\n",
          BADDR(Input()), BADDR(infcb->handle)
    ));

    outfcb->handle = Output();
    outfcb->flags = O_WRONLY | O_APPEND;
    outfcb->opencount = 1;
    outfcb->privflags |= _FCB_DONTCLOSE_FH;
    outdesc->fcb = outfcb;
    outdesc->fdflags = 0;
    D(bug("[__init_stdfiles]Output(): %p, outfcb->handle: %p\n",
          BADDR(Output()), BADDR(outfcb->handle)
    ));

    errfcb->privflags = 0;
    stderrlogic(me, errfcb);
    errfcb->flags = O_WRONLY | O_APPEND;
    errfcb->opencount = 1;
    errdesc->fcb = errfcb;
    errdesc->fdflags = 0;
    D(bug("[__init_stdfiles]me->pr_CES: %p, errfcb->handle: %p\n",
          BADDR(me->pr_CES), BADDR(errfcb->handle)
    ));

    /* Std streams may be redirected to files; detect 64-bit support */
    __dos64_probe(infcb);
    __dos64_probe(outfcb);
    __dos64_probe(errfcb);

    FD_ARRAY(PosixCBase)[STDIN_FILENO]  = indesc;
    FD_ARRAY(PosixCBase)[STDOUT_FILENO] = outdesc;
    FD_ARRAY(PosixCBase)[STDERR_FILENO] = errdesc;

    return 1;
}

static int __copy_fdarray(fdesc **__src_fd_array, int fd_slots)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    int i;
    
    for(i = fd_slots - 1; i >= 0; i--)
    {
        if(__src_fd_array[i] && !__fd_slot_is_reserved(__src_fd_array[i]))
        {
            fdesc *copy;

            /* The parent's number is shared, not re-created: __getfdslot()
               retains it for this table (see there). Until the copy is in
               place the slot stays reserved, and the table's disposal
               releases the reference on any failure below. */
            if(__getfdslot(i) != i)
                return 0;

            if((copy = __alloc_fdesc()) == NULL)
                return 0;

            if (!__fcb_retain(__src_fd_array[i]->fcb))
            {
                __free_fdesc(copy);
                __set_errno(PosixCBase, EOVERFLOW);
                return 0;
            }
            /* Local or not is this table's own answer (__getfdslot()
               above), whatever the number is in the parent's. */
            copy->fdlocal = FD_ARRAY(PosixCBase)[i] == FD_RESERVED_LOCAL;
            FD_ARRAY(PosixCBase)[i] = copy;
            FD_ARRAY(PosixCBase)[i]->fdflags = __src_fd_array[i]->fdflags;
            FD_ARRAY(PosixCBase)[i]->fcb = __src_fd_array[i]->fcb;
        }
    }

    return 1;
}

/* The descriptors other libraries make in this task belong to the program
   the table is of, whose end closes them (finalize_namespace()). A new
   table is a new program. Without fd.library 55, or memory, they stay open
   until they are closed. */
static void enter_program(struct PosixCIntBase *PosixCBase, BOOL new)
{
    struct __fd_namespace *space = PosixCBase->fd_namespace;
    struct Library *FDBase;

    if (!__fdlib_available(PosixCBase) || space->registry->lib_Version < 55)
        return;
    FDBase = space->registry;
    if (new)
        space->program = FD_NewProgram();
    PosixCBase->fd_program_entered =
        FD_EnterProgram(space->program, &PosixCBase->fd_program_before);
}

int __init_fd(struct PosixCIntBase *PosixCBase)
{
    BOOL pending;
    struct PosixCIntBase *pPosixCBase;
    struct Task *task = FindTask(NULL);

    PosixCBase->fd_owner = NULL;
    PosixCBase->fd_program_entered = FALSE;
    PosixCBase->fcb_holds = NULL;
    PosixCBase->fcb_holds_count = PosixCBase->fcb_holds_size = 0;
    PosixCBase->fd_namespace = __cwd_admission_namespace(&pending);
    if (pending)
    {
        if (!PosixCBase->fd_namespace)
            return FALSE;
        enter_program(PosixCBase, FALSE);
        return TRUE;
    }

    /* Only ordinary independent opens consult native parent state. Admitted
       workers already own their captured table before this Task exists. */
    pPosixCBase = (struct PosixCIntBase *)__GM_GetBaseParent(PosixCBase);
    PosixCBase->fd_owner = PosixCBase;
    PosixCBase->fd_namespace = __fd_namespace_create(GetETaskID(task));
    if (!PosixCBase->fd_namespace)
        return FALSE;
    enter_program(PosixCBase, TRUE);

    if (pPosixCBase && (pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)))
    {
        /* VFORK_PARENT use case - child manipulates file descriptors prior to calling exec* */
        int res;
        FD_LOCK(pPosixCBase);
        res = __copy_fdarray(FD_ARRAY(pPosixCBase), FD_SLOTS(pPosixCBase));
        FD_UNLOCK(pPosixCBase);

        if (res && (pPosixCBase->flags & EXEC_PARENT) &&
            FD_SLOTS(PosixCBase) > STDIN_FILENO)
        {
            /* RunCommand may inject parameters into inherited Input(). A
               failed copy or a closed stdin must not be dereferenced. */
            fdesc *input = FD_ARRAY(PosixCBase)[STDIN_FILENO];
            if (input && !__fd_slot_is_reserved(input))
            {
                __fcb_lock(input->fcb);
                input->fcb->privflags |= _FCB_FLUSHONREAD;
                __fcb_unlock(input->fcb);
            }
        }

        return res;
    }
    else
        return __init_stdfiles(PosixCBase);
}

void __exit_fd(struct PosixCIntBase *PosixCBase)
{
    struct __fd_namespace *space = PosixCBase->fd_namespace;
    PosixCBase->fd_namespace = NULL;
    if (space && PosixCBase->fd_program_entered)
    {
        struct Library *FDBase = space->registry;
        FD_EnterProgram(PosixCBase->fd_program_before, NULL);
        PosixCBase->fd_program_entered = FALSE;
    }
    __fd_namespace_drop(space);
    FreeVec(PosixCBase->fcb_holds);
    PosixCBase->fcb_holds = NULL;
    PosixCBase->fcb_holds_count = PosixCBase->fcb_holds_size = 0;
}

/* A library the program loaded may have opened this base in the program's
   task, from its initialisation (egl.library does, for the C runtime of its
   own code), and keeps it open for as long as it stays loaded: the last
   close of the program is then not the base's last one, and the base
   outlives the program. The process must not. DOS says when the program is
   over (<dos/programend.h>); a base still open then is ended at once, as at
   its last close (__GM_RetireBase()), and the process with it, as POSIX
   exit() ends it: the descriptors are closed, the record locks released,
   the children and signals let go, the standard bases it published closed.
   The base then only serves the libraries' references: the task's later
   opens get a new base, and the last close frees it, from any task.

   No count of opens can tell this: a library the program is linked with
   opens the base before the program's first instruction, one it loads
   later, after it.

   A thread of the program is a Process of its own, with its own base, which
   would keep the program's table for as long as a library the thread loaded:
   it ends likewise, but already when the thread leaves the program
   (__fd_thread_over()). */
static void program_over(APTR data)
{
    struct PosixCIntBase *base = data;

    base->program_follows = FALSE;
    if (!__cwd_runtime_can_unbind(base))
    {
        bug("[posixc] %s ended inside a C library call: its descriptors stay open\n",
            FindTask(NULL)->tc_Node.ln_Name);
        return;
    }
    __GM_RetireBase(base);
    __stdio_orphan(base);
}

/* The calling thread leaves its program and closes its base next
   (__cwd_admission_leave()). What else is open on it belongs to libraries the
   thread loaded, so the base ends here, and not only with the thread's
   Process: that is after pthread_join() has returned, when the program may
   use the standard streams those libraries name. */
void __fd_thread_over(struct PosixCIntBase *base)
{
    if (!base->program_follows || __GM_GetBaseOpenCount(base) < 2)
        return;
    RemProgramEndHook(&base->program_end);
    program_over(base);
}

static int follow_program(struct PosixCIntBase *base)
{
    base->program_end.ph_Entry = program_over;
    base->program_end.ph_Data = base;
    base->program_follows = AddProgramEndHook(&base->program_end);
    return TRUE;
}

static void unfollow_program(struct PosixCIntBase *base)
{
    if (base->program_follows)
        RemProgramEndHook(&base->program_end);
    base->program_follows = FALSE;
}

/* Can another task be inside, or waiting for, this semaphore? */
static BOOL semaphore_busy(struct SignalSemaphore *sem)
{
    if (!AttemptSemaphore(sem))
        return TRUE;
    ReleaseSemaphore(sem);
    return FALSE;
}

/* frozen is the instance of a task of the calling program that is frozen
   for good: it runs no code again and its memory stays (pthread's parked
   workers). Give back the references it holds, so that the program's end
   closes its descriptors, releases its record locks and finalises the
   process as POSIX exit() does. Its operation in progress, if any, keeps
   what it is inside of allocated: the FileHandle and block (__releasefcb())
   and its own memory. A task frozen inside the table or a mapping edit
   holds or awaits their guard, which the program's end needs: then nothing
   is given back and the process's descriptors stay as they are. */
BOOL __fd_abandon(struct PosixCIntBase *frozen)
{
    struct __fd_namespace *space = frozen->fd_namespace;
    ULONG i, count;
    fcb **holds;

    if (!space)
        return TRUE;
    if (semaphore_busy(&space->guard) || semaphore_busy(&space->map_guard))
        return FALSE;
    count = __atomic_load_n(&frozen->fcb_holds_count, __ATOMIC_ACQUIRE);
    holds = __atomic_load_n(&frozen->fcb_holds, __ATOMIC_ACQUIRE);
    frozen->fcb_holds_count = 0;
    space->frozen_threads = TRUE;
    for (i = 0; i < count; i++)
        __releasefcb(holds[i]);
    frozen->fd_namespace = NULL;
    __fd_namespace_drop(space);
    return TRUE;
}

void __close_on_exec_fdescs(void)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    int i;
    fdesc *fd;

    for (i = FD_SLOTS(PosixCBase) - 1; i >= 0; i--)
    {
        if ((fd = __getfdesc(i)) != NULL)
        {
            D(bug("__close_fdesc_on_exec: checking fd %d\n", i));
            if (fd->fdflags & FD_CLOEXEC)
            {
                D(bug("__close_fdesc_on_exec: closing fd %d\n", i));
                close(i);
            }
        }
    }
}

#include <stdio.h>

void __updatestdio(void)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    struct Process *me;
    fcb *fcb = NULL;

    me = (struct Process *)FindTask(NULL);

    fflush(((struct PosixCBase *)PosixCBase)->_stdin);
    fflush(((struct PosixCBase *)PosixCBase)->_stdout);
    fflush(((struct PosixCBase *)PosixCBase)->_stderr);

    fcb = FD_ARRAY(PosixCBase)[STDIN_FILENO]->fcb;
    forget_handle(fcb);
    fcb->handle = Input();

    fcb = FD_ARRAY(PosixCBase)[STDOUT_FILENO]->fcb;
    forget_handle(fcb);
    fcb->handle = Output();

    fcb = FD_ARRAY(PosixCBase)[STDERR_FILENO]->fcb;
    stderrlogic(me, fcb);
}

ADD2OPENLIB(__init_fd, 2);
ADD2CLOSELIB(__exit_fd, 2);
ADD2ABORTOPENLIB(__exit_fd, 2);
ADD2OPENLIB(follow_program, 95);
ADD2CLOSELIB(unfollow_program, 95);
ADD2ABORTOPENLIB(unfollow_program, 95);

/* Dispatch never borrows an owner table or object across an unprotected gap.
 * Existing owner2 still has to convert its provider teardown to retirement;
 * native owned sockets honor that provider half of the lease contract. */
SIPTR __fdhook(int fd, int operation, IPTR a, IPTR b, IPTR c, LONG *error)
{
    struct Library *FDBase = OpenLibrary("fd.library", 51);
    struct fd_lease lease = {0};
    const struct fd_hooks *hooks;
    SIPTR result = -1;
    LONG retired;
    *error = FDBase ? FD_Acquire(fd, &lease) : EBADF;
    if (*error) {
        if (FDBase) CloseLibrary(FDBase);
        return -1;
    }
    hooks = lease.hooks;
    *error = EBADF;
    /* Every hook used here exists since version 1; later versions only
       append members, so an owner built against an older or newer
       <libraries/fd.h> keeps working. */
    if (!hooks || hooks->fdh_Version < 1) {
        FD_Release(&lease);CloseLibrary(FDBase);return -1;
    }
    if (lease.owner != FD_OWNER_POSIXC) switch (operation) {
    case __FDH_READ:
        if (hooks->fdh_read) { *error=0; result=hooks->fdh_read(lease.data,fd,(APTR)a,b,error); }
        break;
    case __FDH_WRITE:
        if (hooks->fdh_write) { *error=0; result=hooks->fdh_write(lease.data,fd,(CONST_APTR)a,b,error); }
        break;
    case __FDH_CLOSE:
        if (hooks->fdh_close) { *error=0; result=hooks->fdh_close(lease.data,fd,error); }
        break;
    case __FDH_SEEK:
        if (hooks->fdh_lseek) {
            QUAD *position = (QUAD *)a;
            *error = 0;
            *position = hooks->fdh_lseek(lease.data, fd, *position, (LONG)b, error);
            result = *position == -1 ? -1 : 0;
        } else {
            *error = ESPIPE;
        }
        break;
    case __FDH_IOCTL:
        if (hooks->fdh_ioctl) { *error=0; result=hooks->fdh_ioctl(lease.data,fd,a,(APTR)b,error); }
        else *error=ENOTTY;
        break;
    case __FDH_DUP:
        if (hooks->fdh_dup) {
            if (__getfdesc(a)) {
                /* Native replacement needs one registry transaction across
                 * both owners; never destroy the target before it exists. */
                if (lease.owner==FD_OWNER_NATIVE_SOCKET || lease.owner==FD_OWNER_BUFFER) {
                    *error=EOPNOTSUPP;
                    break;
                }
                close(a);
            }
            *error=0; result=hooks->fdh_dup(lease.data,fd,a,error);
        }
        break;
    case __FDH_FCNTL:
        if (hooks->fdh_fcntl) {
            *error=0;result=hooks->fdh_fcntl(lease.data,fd,a,b,error);
        } else if (a==F_GETFD || a==F_SETFD) {
            /* Legacy descriptor owners expose no descriptor flag storage. */
            *error=0; result=0;
        } else if (a==F_GETFL && hooks->fdh_ioctl) {
            LONG nonblock;
            *error=0;
            nonblock=hooks->fdh_ioctl(lease.data,fd,FIONBIO,NULL,error);
            if (nonblock>=0) result=O_RDWR|(nonblock?O_NONBLOCK:0);
        } else if (a==F_SETFL && hooks->fdh_ioctl) {
            int nonblock=(b & O_NONBLOCK)!=0;
            *error=0;result=hooks->fdh_ioctl(lease.data,fd,FIONBIO,&nonblock,error);
        } else if (a==F_DUPFD && hooks->fdh_dup && b<INT_MAX) {
            LONG target=__getfirstfd(b);
            for (;;) {
                if (target==INT_MAX) { *error=EMFILE; break; }
                *error=0; result=hooks->fdh_dup(lease.data,fd,target,error);
                if (result>=0) { result=target; break; }
                /* Legacy bsdsocket.library reserves the exact target in
                   its hook. Another owner can win after __getfirstfd. */
                if (*error!=EBUSY || lease.owner!=FD_OWNER_BSDSOCKET) break;
                target=__getfirstfd(target+1);
            }
        } else *error=EINVAL;
        break;
    }
    retired=FD_Release(&lease);
    /* Only close owns its teardown result. Other operations must preserve
     * their own result when they happen to release a retired reservation. */
    if (operation==__FDH_CLOSE && !*error && retired) { *error=retired;result=-1; }
    CloseLibrary(FDBase);
    (void)c;
    return result;
}
