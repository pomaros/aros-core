#ifndef FD_LIBRARY_H
#define FD_LIBRARY_H

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
*/

#include <exec/types.h>
#include <exec/nodes.h>
#include <aros/types/timeval_s.h>

struct Task;

#ifdef __cplusplus
extern "C" {
#endif

typedef UBYTE fd_owner_t;

#define FD_OWNER_NONE      ((fd_owner_t)0)
#define FD_OWNER_POSIXC    ((fd_owner_t)1)
#define FD_OWNER_BSDSOCKET ((fd_owner_t)2)
#define FD_OWNER_NATIVE_SOCKET ((fd_owner_t)3) /* task-independent sockets */
#define FD_OWNER_BUFFER    ((fd_owner_t)5) /* retained native buffer */
#define FD_OWNER_EVENT     ((fd_owner_t)6) /* event counter (eventfd) */
#define FD_OWNER_MAX       ((fd_owner_t)16)   /* size of the owner-hooks table */

/*
    Readiness (version 54). The bits have the values of <poll.h>, so a
    struct pollfd array can be handed over as it is.
*/
#define FD_POLLIN     0x0001
#define FD_POLLPRI    0x0002
#define FD_POLLOUT    0x0004
#define FD_POLLERR    0x0008
#define FD_POLLHUP    0x0010
#define FD_POLLNVAL   0x0020
#define FD_POLLRDNORM 0x0040
#define FD_POLLRDBAND 0x0080
#define FD_POLLWRNORM 0x0100
#define FD_POLLWRBAND 0x0200

/*
    A notification a readiness provider arms for one FD_Poll() entry.

    FD_Poll() fills in fpa_Task, fpa_Signals and fpa_Events and clears the
    rest before it asks a provider to arm. The provider then makes sure that
    any later change of the object's state that can concern fpa_Events, or
    an error or hangup, does Signal(fpa_Task, fpa_Signals) at least once,
    and sets fpa_Disarm. The readiness the hook returns must be computed
    after the notification is in place (or under the lock the notifier
    takes), so that no change can fall between the two. Signals are hints:
    they may be spurious and may coalesce; FD_Poll() scans again.

    FD_Poll() calls fpa_Disarm exactly once, from the polling task, before
    it releases the entry. When fpa_Disarm returns the provider must no
    longer signal the task or touch the structure. fpa_Node and
    fpa_Private belong to the provider. A provider that cannot arm sets
    fpa_Error to an errno value and leaves fpa_Disarm NULL; the wait then
    fails with that error.
*/
struct fd_poll_arm
{
    struct MinNode fpa_Node;
    struct Task *fpa_Task;
    ULONG fpa_Signals;
    UWORD fpa_Events;   /* FD_POLLIN, FD_POLLPRI and/or FD_POLLOUT */
    UWORD fpa_Reserved;
    LONG fpa_Error;
    void (*fpa_Disarm)(struct fd_poll_arm *arm);
    APTR fpa_Private[2];
};

/*
    A readiness provider: scan the object, and arm a notification when arm
    is not NULL. events holds only FD_POLLIN, FD_POLLPRI and FD_POLLOUT.
    The result is the current state: any of those three bits the object
    is ready for, plus FD_POLLERR and FD_POLLHUP whether asked or not.
    FD_POLLHUP and FD_POLLOUT exclude each other. FD_POLLNVAL alone means
    fd no longer leads to data (closed meanwhile); arm is then left
    unarmed. It must not block.
*/
typedef UWORD (*fd_poll_fn)(APTR data, LONG fd, UWORD events, struct fd_poll_arm *arm);

/*
    Per-owner operation hooks.  Each owner (posixc.library for filesystem
    descriptors, bsdsocket.library for network descriptors) registers one
    table describing how to act on the descriptors it creates.  A consumer
    such as posixc's read()/write() then treats every descriptor uniformly:
    it looks up the owning hooks and calls through them, passing the owner
    data (FD_GetData()) as the object to act on.

    Each hook reports errors by writing an errno-style code through perror
    (left untouched on success) and returning -1 (or 0/NULL as appropriate).
    A NULL hook pointer means "operation not supported"; the caller then
    substitutes a sensible errno (e.g. ESPIPE/ENOTTY).

    Every hook also gets the descriptor, fd. The caller read data without a
    lock, so another task may have closed fd and freed the object meanwhile;
    the owner checks fd still leads to data, under its own lock, before it
    touches the object.
*/
struct fd_hooks
{
    ULONG   fdh_Version;                                             /* FD_HOOKS_VERSION */
    SIPTR   (*fdh_read) (APTR data, LONG fd, APTR buf, IPTR nbytes, LONG *perror);
    SIPTR   (*fdh_write)(APTR data, LONG fd, CONST_APTR buf, IPTR nbytes, LONG *perror);
    /* fd is the specific descriptor being closed - a single object (socket)
       may be referenced by several descriptors (dup()), so the owner must
       release exactly this one, not merely one that maps to the object. */
    LONG    (*fdh_close)(APTR data, LONG fd, LONG *perror);
    QUAD    (*fdh_lseek)(APTR data, LONG fd, QUAD offset, LONG whence, LONG *perror);
    LONG    (*fdh_ioctl)(APTR data, LONG fd, IPTR request, APTR arg, LONG *perror);
    LONG    (*fdh_fcntl)(APTR data, LONG fd, LONG cmd, IPTR arg, LONG *perror);
    LONG    (*fdh_fstat)(APTR data, LONG fd, APTR statbuf, LONG *perror);
    /* Duplicate the descriptor so that newfd refers to the same object.
       The hook reserves newfd with its owner in fd.library.  Returns 0 on
       success, -1 (with *perror) on failure. */
    LONG    (*fdh_dup)(APTR data, LONG fd, LONG newfd, LONG *perror);
    /* Version 2: readiness, see fd_poll_fn. NULL when the owner cannot
       report readiness; FD_Poll() then fails with EOPNOTSUPP rather than
       inventing a state. */
    fd_poll_fn fdh_poll;
    /* Version 3. */
    ULONG   fdh_Flags;                                               /* FDHF_#? */
};

/* The end of the program a descriptor was made for closes it, through
   fdh_close and from whatever task ends the program: see FD_EndProgram().
   For an owner with nothing of its own that would close it then. */
#define FDHF_PROGRAM 0x1

/* Versions only append members. A consumer accepts any version >= 1 and
   reads a member only when fdh_Version says it is there. */
#define FD_HOOKS_VERSION 3

/* An operation lease is zero-initialized, non-copyable and owned by one
   caller. Keep fd.library open until release. Its binding is coherent and
   cannot be changed by FD_SetData/FD_Free while held. Providers must use
   FD_Retire and keep their object alive until the retirement callback;
   this API cannot retain an object a provider destroys independently.
   Hook withdrawal/replacement returns EBUSY until every lease and retirement
   callback has completed. Providers must honor that result before unloading. */
struct fd_lease
{
    fd_owner_t owner;
    const struct fd_hooks *hooks;
    APTR data;
    APTR private_record;
};
typedef LONG (*fd_retire_fn)(APTR data, APTR cookie);

LONG FD_Acquire(LONG fd, struct fd_lease *lease);
/* Returns the finalizer result when this release performs retirement,
   otherwise zero. An ordinary operation must preserve its own result/errno. */
LONG FD_Release(struct fd_lease *lease);
/* Withdraw only the exact reservation held by lease. The number is immediately
   reusable. Callback runs once, outside registry exclusion, on the final
   release (possibly in another task). No callback runs inside FD_Retire.
   The provider owns cancellation, close error reporting and callback context. */
LONG FD_Retire(struct fd_lease *lease, fd_retire_fn retire, APTR cookie);
/* Provider-side withdrawal requires no allocation or new lease. The provider
   must hold its own object reference and serialize its descriptor table while
   matching fd/owner/data; generic consumers must use lease identity instead.
   On success the reservation is detached. With no admitted users, the callback
   runs before return and its result is written to close_error. Otherwise the
   callback is deferred and close_error is zero. The output pointer is never
   retained. A nonzero function result means nothing was detached; it is
   separate from a completed close whose callback reported an error. */
LONG FD_RetireOwner(LONG fd, fd_owner_t owner, APTR data,
                   fd_retire_fn retire, APTR cookie, LONG *close_error);

/* Version 52. An exported descriptor owns a provider reference to a buffer.
   provider is a stable identity shared by the provider and its importers.
   On success ownership of payload transfers to the descriptor. release and
   its code must stay valid through the last reference. On failure the caller
   retains ownership and outfd is untouched. flags may contain FD_CLOEXEC.
   Seek to offset zero from SEEK_END to query size, or SEEK_SET for zero. */
struct fd_buffer {
    CONST_APTR provider;
    APTR payload;
    QUAD size;
    BOOL writable;
    void (*release)(APTR payload);
};
LONG FD_ExportBuffer(const struct fd_buffer *buffer, LONG flags, LONG *outfd);
/* Hold fd.library open and supply a zero-initialized lease. On success,
   payload is borrowed until FD_Release. Provider mismatch returns EINVAL.
   Failure leaves payload untouched and does not acquire a lease. */
LONG FD_AcquireBuffer(LONG fd, CONST_APTR provider, struct fd_lease *lease, APTR *payload);

/* Version 53. Export a CPU-visible buffer with a native virtual address.
   The provider must keep the entire interval mapped until release(payload).
   The descriptor's access mode still limits which views can be acquired. */
LONG FD_ExportMappedBuffer(const struct fd_buffer *buffer, CONST_APTR address,
                           LONG flags, LONG *outfd);
struct fd_buffer_range {
    QUAD offset, length;
    BOOL write;
};
/* Only for callers in the native address space. Returns a leased address
   for the requested byte interval. Keep fd.library and the lease alive
   until the last access. No address or active lease is returned on error. */
LONG FD_AcquireBufferMapping(LONG fd, const struct fd_buffer_range *range,
                             struct fd_lease *lease, APTR *address);

/*
    Version 54. Wait until one of several descriptors is ready, the timeout
    passes or one of the caller's signals arrives.

    An entry with fd_Poll NULL names a registry descriptor: FD_Poll() leases
    it for the whole call, so a concurrent close cannot redirect the wait to
    another object; it does not cancel the wait either. A negative fd is
    skipped (revents 0). A number that leads nowhere reports FD_POLLNVAL,
    and the call then only scans the other entries once. An entry with
    fd_Poll set names an object its caller resolved and keeps alive (a
    C library's own descriptors); fd and fd_Object are passed to fd_Poll.

    revents holds the requested bits that are ready (FD_POLLRDNORM and
    FD_POLLWRNORM follow FD_POLLIN and FD_POLLOUT, FD_POLLRDBAND
    follows FD_POLLPRI) plus FD_POLLERR, FD_POLLHUP and FD_POLLNVAL.

    timeout NULL waits without limit; zero scans once. One deadline spans
    all spurious wakes. The task sleeps in Exec Wait() on a signal of its
    own, which every armed provider and the timer send; nothing polls.

    signals, when not NULL, holds Exec signals that also end the wait, as
    in WaitSelect(). On return it holds those that arrived (they are
    cleared from the task); the entries are scanned once more first.

    The result is an errno value, or 0 with *ready set to the number of
    entries whose revents is not zero. EINVAL: bad arguments or more than
    FD_POLL_MAX entries. EOPNOTSUPP: an owner without a readiness hook.
    EAGAIN: the task has no free signal. ENOMEM.
*/
#define FD_POLL_MAX 65536
struct fd_pollsource
{
    LONG fd_Fd;
    UWORD fd_Events;
    UWORD fd_Revents;
    fd_poll_fn fd_Poll;
    APTR fd_Object;
};
LONG FD_Poll(struct fd_pollsource *sources, ULONG count,
             const struct timeval *timeout, ULONG *signals, LONG *ready);

/*
    Version 54. An event counter descriptor (Linux eventfd semantics). A read
    of 8 bytes or more returns the counter and resets it to zero, or with
    FD_EVENT_SEMAPHORE returns 1 and decrements it; a read of a zero counter
    waits, or fails with EAGAIN when non-blocking. A write of an 8-byte
    value adds it; it waits (EAGAIN) while the sum would pass
    0xfffffffffffffffe, and the value ~0 is EINVAL. FD_POLLIN while the
    counter is not zero, FD_POLLOUT while one more can be added. A write
    from any task wakes every task polling for it at once.
    F_SETFL O_NONBLOCK and FIONBIO change the open description (shared by
    duplicates); FD_CLOEXEC belongs to each number.
*/
#define FD_EVENT_SEMAPHORE 0x1
#define FD_EVENT_NONBLOCK  0x2
#define FD_EVENT_CLOEXEC   0x4
LONG FD_CreateEvent(ULONG initval, ULONG flags, LONG *outfd);

/*
    Version 55. The program a descriptor belongs to.

    POSIX exit() closes every descriptor of the process, and programs count
    on it: they leave sockets and event counters open when they end. The
    numbers here are the system's, so each one records the program whose task
    made it (FD_Alloc(), FD_Reserve(), and all that build on them). A C
    library names its program with FD_NewProgram(), makes each of the
    program's tasks work for it with FD_EnterProgram(), and calls
    FD_EndProgram() once none of them runs any more.

    A task that entered no program makes descriptors that belong to none, and
    those stay until they are closed. The same holds for the tasks a program
    creates without its C library.

    A number handed to another program still belongs to the one that made it.
    The receiver keeps it past the giver's end with FD_Adopt().
*/
/* A new identity, never 0. */
ULONG FD_NewProgram(void);
/* The calling task works for program from now on, 0 for none. previous, when
   not NULL, gets what it worked for, to be entered again when a program run
   inside another one's task ends. FALSE, and no change, without memory. */
BOOL FD_EnterProgram(ULONG program, ULONG *previous);
/* Close the program's descriptors whose owner asks for it (FDHF_PROGRAM);
   any task may call. Returns how many it closed. */
ULONG FD_EndProgram(ULONG program);
/* The descriptor belongs to the calling task's program from now on, or to
   none if the task works for none. 0, or EBADF. */
LONG FD_Adopt(LONG fd);

LONG FD_Alloc(LONG startfd, fd_owner_t owner, APTR data, LONG *outfd);
LONG FD_Reserve(LONG fd, fd_owner_t owner, APTR data);
LONG FD_Free(LONG fd, fd_owner_t owner);
/* Version 51: retain an existing reservation for an inherited descriptor.
   Each successful retain must be balanced by FD_Free(). All references share
   one owner data pointer; retaining the number does not retain or copy its
   object. The owner must keep the object valid until the final FD_Free(), or
   use NULL as the owner data. A non-final FD_Free() leaves the pointer unchanged.
   FD_SetData() replaces the pointer for all references. The owner must
   synchronize replacement and object destruction with hook users under its
   own lock; checking FD_GetData() alone does not keep the object alive. */
LONG FD_Retain(LONG fd, fd_owner_t owner);
LONG FD_Check(LONG fd);
fd_owner_t FD_GetOwner(LONG fd);
APTR FD_GetData(LONG fd);
LONG FD_SetData(LONG fd, fd_owner_t owner, APTR data);
LONG FD_SetOwnerHooks(fd_owner_t owner, const struct fd_hooks *hooks);
const struct fd_hooks *FD_GetOwnerHooks(fd_owner_t owner);

#ifdef __cplusplus
}
#endif

#endif /* FD_LIBRARY_H */
