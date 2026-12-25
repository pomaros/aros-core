#ifndef ___FDESC_H
#define ___FDESC_H

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER
    $Id$

    Desc: file descriptors handling internals - header file
    Lang: english
*/

#include <dos/dos.h>
#include <exec/semaphores.h>
#include <exec/lists.h>

struct __flock_file;
struct __fcb_pidfd;

/* file control block - one per file handle */
struct reclock_file;

typedef struct _fcb
{
    BPTR handle;// if privflags has flag _FCB_ISDIR: BCPL pointer to struct FileLock
                // otherwise: BCPL pointer to struct FileHandle
    int  flags;
    /* Descriptor references plus retained in-flight operations. */
    unsigned int opencount;
    unsigned int privflags;
    /* Serialises DOS operations on the shared handle. A single fcb (one DOS
       FileHandle) is shared between descriptors that are dup'd, inherited
       across vfork()/exec*(), or reached from pthread workers through the
       creator's descriptor table. DOS FileHandles carry buffer/position
       state and are not safe for concurrent use, so read/write serialise
       on this. Initialised at fcb creation. */
    struct SignalSemaphore io_lock;
    /* The file record locks know this handle by (see __reclock.c), once
       a lock operation has named it. */
    struct reclock_file *reclock;
    /* flock(): an advisory lock belongs to the open file description, so it
       is kept here and released when the last descriptor is closed. Guarded
       by the flock registry lock (flock.c), not by io_lock. */
    struct MinNode flock_node;          /* in the file's list of holders */
    struct __flock_file *flock_file;    /* NULL when no lock is held */
    struct Task *flock_task;            /* Task that obtained the lock */
    int flock_mode;                     /* LOCK_SH or LOCK_EX */
    /* Position set by lseek() beyond the end of the file, 0 when none (a
       position past EOF is never 0). POSIX lseek() does not change the
       file, so the DOS handle stays where it was and the gap is only
       zero-filled when data is written there; reads at the position see
       EOF. Maintained by the __dos64 helpers under io_lock. */
    QUAD seekpastend;
    /* Date to give the file when it is closed, NULL when none: utimes() on
       a file that is open for writing here. DOS stamps a written file when
       it is closed, which would replace the date that was set. */
    struct DateStamp *closedate;
    /* pidfd_open(): the child this descriptor watches (_FCB_PIDFD) */
    struct __fcb_pidfd *pidfd;

} fcb;

#include <proto/exec.h>
/* Serialise a whole POSIX/stdio operation against concurrent use of the
   same shared DOS handle. Recursive (SignalSemaphore), so a syscall may
   hold it across a sequence that itself calls the __dos64_* primitives
   (which also lock). A NULL/absent handle needs no serialisation.
   A transfer holds it: on a regular file it keeps the position that a
   positioned operation (pread()/pwrite() by seek, transfer, seek back)
   moves out of reach of a plain read() or write(). It never covers a wait
   for another party: read() and write() wait for a pipe or a console to
   be ready before they take it, and reference counting, dup() and close()
   do not take it at all, so a descriptor stays usable while a read runs. */
static inline void __fcb_lock(fcb *f)   { if (f) ObtainSemaphore(&f->io_lock); }
static inline void __fcb_unlock(fcb *f) { if (f) ReleaseSemaphore(&f->io_lock); }

/* Count the descriptors on an fcb, and the operations in progress on it
   (__fcb_hold()). io_lock is not taken for this: a Task that waits in a
   read holds it for as long as the read takes, and a descriptor must be
   dup'd, inherited or closed meanwhile (a child started while a thread of
   the program reads a pipe inherits that pipe). Both return the new count.
   The count changes in one atomic step: the Tasks of a program run on
   several CPUs, which Forbid() does not keep apart.
   The caller of __fcb_retain() must already own a reference or hold the
   descriptor-table guard protecting one. A retired block is never revived
   and the count never wraps: 0 is returned then, and nothing is counted. */
static inline unsigned int __fcb_retain(fcb *f)
{
    unsigned int count = __atomic_load_n(&f->opencount, __ATOMIC_RELAXED);

    do
    {
        if (!count || count == (unsigned int)-1)
            return 0;
    } while (!__atomic_compare_exchange_n(&f->opencount, &count, count + 1,
                FALSE, __ATOMIC_RELAXED, __ATOMIC_RELAXED));

    return count + 1;
}

/* The caller that gets 0 disposes of the block: see __releasefcb(), which
   is what the rest of the library calls. */
static inline unsigned int __fcb_release(fcb *f)
{
    return __atomic_sub_fetch(&f->opencount, 1, __ATOMIC_ACQ_REL);
}

/* Retain under the table guard; error is zero for an absent/foreign fd, or
   EOVERFLOW when a local file cannot admit another operation. */
fcb *__holdfcb(int fd, int *error);
/* Give a reference back; the last one closes the handle and frees the block */
void __releasefcb(fcb *file);
/* The same for an operation of the calling task, which records the
   reference in its instance until __fcb_put() (see fcb_holds). */
fcb *__fcb_hold(int fd, int *error);
void __fcb_put(fcb *file);
/* The calling program gives back what the frozen task with this instance
   held of its descriptor table (__cwd_admission_abandon()). FALSE: the task
   is frozen inside the table, nothing was given back. */
struct PosixCIntBase;
BOOL __fd_abandon(struct PosixCIntBase *frozen);
void __fd_thread_over(struct PosixCIntBase *base);

/* privflags */
#define _FCB_ISDIR        ((unsigned int)1<<0)
#define _FCB_DONTCLOSE_FH ((unsigned int)1<<1)
#define _FCB_FLUSHONREAD  ((unsigned int)1<<2)
#define _FCB_CONSOLERAW   ((unsigned int)1<<3)
/* What poll()/select() found the handle to be, once asked (_FCB_POLL_MASK) */
#define _FCB_POLL_HANDLER ((unsigned int)1<<4) /* answers ACTION_POLL */
#define _FCB_POLL_PLAIN   ((unsigned int)1<<6) /* always ready */
#define _FCB_POLL_MASK    (_FCB_POLL_HANDLER | _FCB_POLL_PLAIN)
/* A pidfd_open() descriptor; its handle is NIL: */
#define _FCB_PIDFD        ((unsigned int)1<<7)
#define _FCB_FH64         ((unsigned int)1<<14)
#define _FCB_FS64         ((unsigned int)1<<15)

#define FLUSHONREADCHECK                                                \
    if (__builtin_expect(fdesc->fcb->privflags & _FCB_FLUSHONREAD, 0))  \
    {                                                                   \
        fdesc->fcb->privflags &= ~_FCB_FLUSHONREAD;                     \
        __fcb_lock(fdesc->fcb);                                         \
        Flush(fdesc->fcb->handle);                                      \
        __fcb_unlock(fdesc->fcb);                                       \
    }

/* file descriptor structure - one per descriptor */
typedef struct _fdesc
{
    fcb  *fcb;
    int  fdflags;
    int  fdlocal;     /* the number is not reserved in fd.library for this
                         descriptor: another subsystem holds it there (a
                         socket of another process), and this descriptor
                         stands for the number in this table only. */
} fdesc;

struct PosixCIntBase;
struct __fd_namespace;
/* Borrowed only while the calling runtime remains open. */
struct __fd_namespace *__fd_namespace_current(void);
struct __fd_namespace *__fd_namespace_capture(void);
void __fd_namespace_drop(struct __fd_namespace *space);
void __fdesc_lock(void);
void __fdesc_unlock(void);
int __getfdslots(void);
fdesc *__getfdesc(register int fd);
void __setfdesc(register int fd, fdesc *fdesc);
int __getfdslot(int wanted_fd);
int __dupfd(int oldfd, int minimum, int flags);
/* wanted_fd for __getfdslot()/__open(): the lowest free fd, picked and
   reserved under the table lock so two Tasks cannot get the same one */
#define __FD_FIRSTFREE (-2)
int __getfirstfd(register int startfd);
/* The lowest free fd not below minimum, picked and reserved in one step */
int __getfreefdslot(int minimum);
int __open(int wanted_fd, const char *pathname, int flags, int mode);
void __updatestdio(void);
LONG __oflags2amode(int flags);
fdesc *__alloc_fdesc(void);
void __free_fdesc(fdesc *fdesc);
void __close_on_exec_fdescs(void);
/* Release the flock() lock of a description whose last descriptor is
   being closed (flock.c). */
void __flock_release(fcb *f);

/* Resolve the operation hooks for a descriptor owned by another subsystem
   (e.g. a bsdsocket.library socket) through fd.library.  Returns the hooks
   and, via datap, the owner data to act on; returns NULL for a plain posixc
   file descriptor (handled locally) or when fd.library is unavailable. */
struct fd_hooks;
const struct fd_hooks *__getfdhooks(int fd, APTR *datap);

/* Coherent foreign-owner call admission. Every call retains fd.library and
 * its hook binding until completion; providers must also retire their objects. */
#define __FDH_READ 1
#define __FDH_WRITE 2
#define __FDH_CLOSE 3
#define __FDH_IOCTL 4
#define __FDH_FCNTL 5
#define __FDH_DUP 6
#define __FDH_SEEK 7 /* a: QUAD *offset/result, b: POSIX whence */
SIPTR __fdhook(int fd, int operation, IPTR a, IPTR b, IPTR c, LONG *error);

#endif /* ___FDESC_H */
