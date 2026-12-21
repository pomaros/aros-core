/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
*/

#include <dos/dos.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/arossupport.h>
#include <dos/dosextens.h>
#include <dos/dos64.h>

#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "__dos64.h"
#include "__cwd_runtime.h"
#include "__stat.h"
#include "__posixc_time.h"

#include <sys/stat.h>


static mode_t __prot_a2u(ULONG protect);
static uid_t  __id_a2u(UWORD id);
static void hashlittle2(const void *key, size_t length,
                                   uint32_t *pc, uint32_t *pb);
static void __fill_statbuffer(
    struct stat          *sb,
    char                 *buffer,
    struct FileInfoBlock *fib,
    int                  fallback_to_defaults,
    BPTR                 lock,
    struct MsgPort       *port);
static void __fill_stat64buffer(
    struct stat64          *sb,
    char                 *buffer,
    struct FileInfoBlock *fib,
    int                  fallback_to_defaults,
    BPTR                 lock,
    struct MsgPort       *port);

/* The block size of the volume a handler serves, 0 when it is not known
   yet and no lock is given to ask with. It is a guideline for buffer sizes
   and a volume keeps it while mounted, so one Info() per handler is enough;
   stat() used to send one per call. */
static ULONG stat_blocksize(struct MsgPort *port, BPTR lock)
{
    static struct { struct MsgPort *port; ULONG size; } known[8];
    static unsigned int next;
    struct InfoData info;
    ULONG size = 0;
    unsigned int i;

    if (port)
    {
        Forbid();
        for (i = 0; i < 8; i++)
            if (known[i].size && known[i].port == port)
                size = known[i].size;
        Permit();
    }
    if (size || !lock)
        return size;
    /* 1024 when Info() does not succeed */
    if (!Info(lock, &info) || !info.id_BytesPerBlock)
        return 1024;
    if (port)
    {
        Forbid();
        i = next++ % 8;
        known[i].port = port;
        known[i].size = info.id_BytesPerBlock;
        Permit();
    }
    return info.id_BytesPerBlock;
}

/* Use the handler's final-component result, without DOS Lock's automatic
   soft-link resolution. The DevProc iterator preserves multidirectory assigns. */
static BPTR stat_locate(struct MsgPort *port, BPTR base, const char *path)
{
    BSTR name = CreateBSTR((CONST_STRPTR)path);
    BPTR result;
    LONG error;
    if (!name) { SetIoErr(ERROR_NO_FREE_STORE); return BNULL; }
    result = (BPTR)DoPkt(port, ACTION_LOCATE_OBJECT, (SIPTR)base,
        (SIPTR)name, SHARED_LOCK, 0, 0);
    error = result ? 0 : IoErr();
    FreeVec(BADDR(name));
    SetIoErr(error);
    return result;
}

/* Keep the selected assign entry. Reopening its named prefix could select
   an earlier directory. A borrowed root is examined without duplicating it. */
static BPTR stat_entry_parent(struct DevProc *device, const char *relative,
    BOOL *owned)
{
    char *path = AllocVec(strlen(relative) + 1, MEMF_ANY);
    BPTR parent = BNULL;
    LONG error = ERROR_NO_FREE_STORE;
    *owned = FALSE;
    if (!path) { SetIoErr(error); return BNULL; }
    strcpy(path, relative);
    *FilePart((CONST_STRPTR)path) = '\0';
    if (!*path && device->dvp_Lock)
    {
        parent = device->dvp_Lock;
        error = 0;
    }
    else
    {
        parent = stat_locate(device->dvp_Port, device->dvp_Lock, path);
        error = parent ? 0 : IoErr();
        *owned = parent != BNULL;
        if (!parent && error == ERROR_IS_SOFT_LINK)
        {
            BPTR root = device->dvp_Lock;
            BOOL root_owned = FALSE;
            if (!root)
            {
                root = stat_locate(device->dvp_Port, BNULL, "");
                root_owned = root != BNULL;
                if (!root) { error = IoErr(); goto out; }
            }
            /* Existing task-local dirfd selection follows intermediate links
               without changing the caller's native Process directories. */
            BPTR previous = __cwd_runtime_override(root);
            parent = Lock(path, SHARED_LOCK);
            error = parent ? 0 : IoErr();
            __cwd_runtime_override(previous);
            if (root_owned) UnLock(root);
            *owned = parent != BNULL;
        }
    }
out:
    FreeVec(path);
    SetIoErr(error);
    return parent;
}

int __stat(BPTR lock, struct stat *sb, BOOL filehandle)
{
    struct FileInfoBlock *fib;
    UBYTE *buffer;
    int buffersize = 256;
    int fallback_to_defaults = 0;
    BOOL Examined;

    fib = AllocVec(sizeof(struct FileInfoBlock), MEMF_PUBLIC | MEMF_CLEAR);

    if (!fib)
    {
        errno = __stdc_ioerr2errno(IoErr());

        return -1;
    }

    Examined = filehandle
             ? __dos64_examine(lock, fib, __DOS64_EXAMINE_FH)
             : __dos64_examine(lock, fib, __DOS64_EXAMINE);
    if (!Examined)
    {
        if(IoErr() == ERROR_NOT_IMPLEMENTED ||
           IoErr() == ERROR_ACTION_NOT_KNOWN)
        {
            fallback_to_defaults = 1;
        }
        else
        {
            errno = __stdc_ioerr2errno(IoErr());
            FreeVec(fib);
            return -1;
        }
    }

    /* A handler that identifies the object needs no name. Otherwise get
       the full path of the object and use its hash: one ParentDir and one
       Examine per path component. */
    if (!fallback_to_defaults && (fib->fib_ActExtFlags & FIBEXTF_OBJECTKEY))
        buffer = NULL;
    else do
    {
        BOOL GotName;

        if(!(buffer = AllocVec(buffersize, MEMF_ANY)))
        {
            errno = ENOMEM;
            FreeVec(fib);
            return -1;
        }

        GotName = filehandle
                ? NameFromFH(lock, buffer, buffersize)
                : NameFromLock(lock, buffer, buffersize);
        if(GotName)
            break;
        else if(   IoErr() == ERROR_OBJECT_IN_USE
                || IoErr() == ERROR_NOT_IMPLEMENTED
                || IoErr() == ERROR_ACTION_NOT_KNOWN
                || (IoErr() == ERROR_OBJECT_NOT_FOUND && fib->fib_EntryType == ST_PIPEFILE))
        {
            /* We can't retrieve name because lock is an exclusive lock
               or Examine is not implemented in this handler
               or the lock refers to an XPIPE: file having always empty name */
            buffer[0] = '\0';
            break;
        }
        else if(IoErr() != ERROR_LINE_TOO_LONG)
        {
            errno = __stdc_ioerr2errno(IoErr());
            FreeVec(fib);
            FreeVec(buffer);
            return -1;
        }
        FreeVec(buffer);
        buffersize *= 2;
    }
    while(TRUE);

    // We need a FileLock. Otherwise a call of Info() within __fill_statbuffer() will crash
    // FIXME: how can we get a lock on an exclusive file?
    if (filehandle)
    {
        /* The block size needs a lock the first time only */
        struct MsgPort *port = ((struct FileHandle *)BADDR(lock))->fh_Type;
        BPTR filelock = stat_blocksize(port, BNULL) ? BNULL : DupLockFromFH(lock);
        __fill_statbuffer(sb, (char*) buffer, fib, fallback_to_defaults, filelock, port);
        if (filelock)
            UnLock(filelock);
    }
    else
    {
        __fill_statbuffer(sb, (char*) buffer, fib, fallback_to_defaults, lock,
            lock ? ((struct FileLock *)BADDR(lock))->fl_Task : NULL);
    }

    FreeVec(buffer);
    FreeVec(fib);

    return 0;
}

int __stat64(BPTR lock, struct stat64 *sb, BOOL filehandle)
{
    struct FileInfoBlock *fib;
    UBYTE *buffer;
    int buffersize = 256;
    int fallback_to_defaults = 0;
    BOOL Examined;

    fib = AllocVec(sizeof(struct FileInfoBlock), MEMF_PUBLIC | MEMF_CLEAR);

    if (!fib)
    {
        errno = __stdc_ioerr2errno(IoErr());

        return -1;
    }

    Examined = filehandle
             ? __dos64_examine(lock, fib, __DOS64_EXAMINE_FH)
             : __dos64_examine(lock, fib, __DOS64_EXAMINE);
    if (!Examined)
    {
        if(IoErr() == ERROR_NOT_IMPLEMENTED ||
           IoErr() == ERROR_ACTION_NOT_KNOWN)
        {
            fallback_to_defaults = 1;
        }
        else
        {
            errno = __stdc_ioerr2errno(IoErr());
            FreeVec(fib);
            return -1;
        }
    }

    /* A handler that identifies the object needs no name. Otherwise get
       the full path of the object and use its hash: one ParentDir and one
       Examine per path component. */
    if (!fallback_to_defaults && (fib->fib_ActExtFlags & FIBEXTF_OBJECTKEY))
        buffer = NULL;
    else do
    {
        BOOL GotName;

        if(!(buffer = AllocVec(buffersize, MEMF_ANY)))
        {
            errno = ENOMEM;
            FreeVec(fib);
            return -1;
        }

        GotName = filehandle
                ? NameFromFH(lock, buffer, buffersize)
                : NameFromLock(lock, buffer, buffersize);
        if(GotName)
            break;
        else if(   IoErr() == ERROR_OBJECT_IN_USE
                || IoErr() == ERROR_NOT_IMPLEMENTED
                || IoErr() == ERROR_ACTION_NOT_KNOWN
                || (IoErr() == ERROR_OBJECT_NOT_FOUND && fib->fib_EntryType == ST_PIPEFILE))
        {
            /* We can't retrieve name because lock is an exclusive lock
               or Examine is not implemented in this handler
               or the lock refers to an XPIPE: file having always empty name */
            buffer[0] = '\0';
            break;
        }
        else if(IoErr() != ERROR_LINE_TOO_LONG)
        {
            errno = __stdc_ioerr2errno(IoErr());
            FreeVec(fib);
            FreeVec(buffer);
            return -1;
        }
        FreeVec(buffer);
        buffersize *= 2;
    }
    while(TRUE);

    // We need a FileLock. Otherwise a call of Info() within __fill_statbuffer() will crash
    // FIXME: how can we get a lock on an exclusive file?
    if (filehandle)
    {
        /* The block size needs a lock the first time only */
        struct MsgPort *port = ((struct FileHandle *)BADDR(lock))->fh_Type;
        BPTR filelock = stat_blocksize(port, BNULL) ? BNULL : DupLockFromFH(lock);
        __fill_stat64buffer(sb, (char*) buffer, fib, fallback_to_defaults, filelock, port);
        if (filelock)
            UnLock(filelock);
    }
    else
    {
        __fill_stat64buffer(sb, (char*) buffer, fib, fallback_to_defaults, lock,
            lock ? ((struct FileLock *)BADDR(lock))->fl_Task : NULL);
    }

    FreeVec(buffer);
    FreeVec(fib);

    return 0;
}

static void __fill_stat_pathbuffer(void *sb, char *path,
    struct FileInfoBlock *fib, int fallback, BPTR lock, BOOL wide)
{
    struct MsgPort *port = lock ? ((struct FileLock *)BADDR(lock))->fl_Task : NULL;

    if (wide)
        __fill_stat64buffer(sb, path, fib, fallback, lock, port);
    else
        __fill_statbuffer(sb, path, fib, fallback, lock, port);
}

/* stat() of an absolute name in one packet: ACTION_EXAMINE_NAME64 has the
   handler find the object and describe it, where Lock(), Examine() and
   UnLock() were three packets. Returns 0 when done, -1 with errno set, and
   1 when the caller must go the long way: the handler does not know the
   packet or gives no object key, a soft link or an exclusive lock is in the
   way, or the volume's block size has never been asked for. */
int __stat_by_name(const char *path, void *sb, BOOL wide)
{
    static struct MsgPort *unknown[4];  /* handlers that refused the packet */
    static unsigned int next_unknown;
    const char *relative = strchr(path, ':');
    struct DevProc *device = NULL;
    struct FileInfoBlock *fib;
    int result = 1;
    unsigned int i;

    if (!relative)
        return 1;
    relative++;
    fib = AllocVec(sizeof(struct FileInfoBlock), MEMF_PUBLIC | MEMF_CLEAR);
    if (!fib)
        return 1;
    while (result == 1 && (device = GetDeviceProc(path, device)) != NULL)
    {
        struct MsgPort *port = device->dvp_Port;
        BSTR name;
        LONG error;

        for (i = 0; i < 4; i++)
            if (unknown[i] == port)
                break;
        if (i < 4 || !stat_blocksize(port, BNULL))
            break;
        name = CreateBSTR((CONST_STRPTR)relative);
        if (!name)
            break;
        fib->fib_ActExtFlags = 0;
        fib->fib_ReqExtFlags = 0;
        if (DoPkt(port, ACTION_EXAMINE_NAME64, (SIPTR)device->dvp_Lock,
            (SIPTR)name, (SIPTR)MKBADDR(fib), 0, 0))
        {
            FreeVec(BADDR(name));
            if (!(fib->fib_ActExtFlags & FIBEXTF_OBJECTKEY))
                break;
            if (wide)
                __fill_stat64buffer(sb, NULL, fib, 0, BNULL, port);
            else
                __fill_statbuffer(sb, NULL, fib, 0, BNULL, port);
            result = 0;
            break;
        }
        error = IoErr();
        FreeVec(BADDR(name));
        if (error == ERROR_OBJECT_NOT_FOUND)
        {
            /* the next directory of a multi-directory assign, if any */
            if (device->dvp_Flags & DVPF_ASSIGN)
                continue;
            errno = ENOENT;
            result = -1;
        }
        else if (error == ERROR_ACTION_NOT_KNOWN || error == ERROR_NOT_IMPLEMENTED)
            unknown[next_unknown++ % 4] = port;
        break;
    }
    if (device)
        FreeDeviceProc(device);
    else if (result == 1 && IoErr() == ERROR_NO_MORE_ENTRIES)
    {
        /* every directory of the assign was asked */
        errno = ENOENT;
        result = -1;
    }
    FreeVec(fib);
    return result;
}

static int __stat_from_path_common(const char *path, void *sb, BOOL wide,
    BPTR supplied_parent)
{
    int                  len;
    char                 *mypath = NULL;
    char                 *filepart = NULL;
    char                 *split;
    struct FileInfoBlock *fib = NULL;
    BPTR                 lock = BNULL;
    int                  fallback_to_defaults = 0;
    BOOL                 loop;
    int                  res = -1;

    /* copy path and strip trailing slash */
    len = strlen(path);
    if (!(mypath = AllocVec(len + 1, MEMF_ANY)))
    {
        errno = ENOMEM;
        goto out;
    }
    strcpy(mypath, path);
    if (len && mypath[len-1] == '/')
        mypath[len-1] = '\0';

    /* Split the entry from its parent, whose Lock below uses the retained
       cwd/dirfd context rather than a worker's native Process fields. */
    split = FilePart(mypath);
    filepart = AllocVec(strlen(split) + 1, MEMF_ANY);
    if (!filepart)
    {
        errno = ENOMEM;
        goto out;
    }
    strcpy(filepart, split);
    *split = '\0';

    fib = AllocVec(sizeof(struct FileInfoBlock), MEMF_PUBLIC | MEMF_CLEAR);
    if (!fib)
    {
        errno = ENOMEM;
        goto out;
    }
    lock = supplied_parent ? supplied_parent : Lock(mypath, SHARED_LOCK);
    if (!lock)
    {
        errno = __stdc_ioerr2errno(IoErr());
        goto out;
    }

    /* examine parent directory of object to stat */
    if (!__dos64_examine(lock, fib, __DOS64_EXAMINE))
    {
        if (IoErr() == ERROR_NOT_IMPLEMENTED ||
            IoErr() == ERROR_ACTION_NOT_KNOWN)
            fallback_to_defaults = 1;
        else
        {
            errno = __stdc_ioerr2errno(IoErr());
            goto out;
        }
    }

    if (*filepart == '\0' || fallback_to_defaults)
    {
        __fill_stat_pathbuffer(sb, mypath, fib, fallback_to_defaults, lock, wide);
        res = 0;
    }
    else
        /* examine entries of parent directory until we find the object to stat */
        do
        {
            loop = __dos64_examine(lock, fib, __DOS64_EXAMINE_NEXT);

            if (loop)
            {
                if (stricmp(fib->fib_FileName, filepart) == 0)
                {
                    __fill_stat_pathbuffer(sb, mypath, fib, 0, lock, wide);
                    res = 0;
                    break;
                }

                continue;
            }

            if (IoErr() != ERROR_NO_MORE_ENTRIES)
                errno = __stdc_ioerr2errno(IoErr());
            else
                /* nothing found to stat */
                errno = ENOENT;
        }
        while (loop);

out:
    FreeVec(mypath);
    if (lock && !supplied_parent)
        UnLock(lock);


    FreeVec(filepart);

    if (fib)
        FreeVec(fib);

    return res;
}

int __stat_from_path(const char *path, struct stat *sb)
{
    return __stat_from_path_common(path, sb, FALSE, BNULL);
}

int __stat64_from_path(const char *path, struct stat64 *sb)
{
    return __stat_from_path_common(path, sb, TRUE, BNULL);
}


int __posixc_lstat_path(const char *path, void *sb, BOOL wide)
{
    struct DevProc *device = NULL;
    const char *relative = strchr(path, ':');
    BPTR lock;
    int result = -1, saved_errno;
    LONG error;

    /* A root or trailing directory separator has no final link component. */
    if (!*FilePart((STRPTR)path))
    {
        lock = Lock(path, SHARED_LOCK);
        if (!lock) { errno = __stdc_ioerr2errno(IoErr()); return -1; }
        result = wide ? __stat64(lock, sb, FALSE) : __stat(lock, sb, FALSE);
        saved_errno = errno;
        UnLock(lock);
        errno = saved_errno;
        return result;
    }
    relative = relative ? relative + 1 : path;
    while ((device = GetDeviceProc(path, device)) != NULL)
    {
        lock = stat_locate(device->dvp_Port, device->dvp_Lock, relative);
        if (lock)
        {
            result = wide ? __stat64(lock, sb, FALSE) : __stat(lock, sb, FALSE);
            saved_errno = errno;
            UnLock(lock);
            errno = saved_errno;
            break;
        }
        error = IoErr();
        if (error == ERROR_OBJECT_NOT_FOUND) continue;
        if (error == ERROR_IS_SOFT_LINK || error == ERROR_OBJECT_IN_USE)
        {
            BOOL owned;
            BPTR parent = stat_entry_parent(device, relative, &owned);
            if (parent)
            {
                result = __stat_from_path_common(path, sb, wide, parent);
                saved_errno = errno;
                if (owned) UnLock(parent);
                errno = saved_errno;
            }
            else errno = __stdc_ioerr2errno(IoErr());
        }
        else errno = __stdc_ioerr2errno(error);
        break;
    }
    if (!device)
    {
        error = IoErr();
        if (!error || error == ERROR_NO_MORE_ENTRIES) error = ERROR_OBJECT_NOT_FOUND;
        errno = __stdc_ioerr2errno(error);
    }
    saved_errno = errno;
    if (device) FreeDeviceProc(device);
    errno = saved_errno;
    return result;
}


static mode_t __prot_a2u(ULONG protect)
{
    mode_t uprot = 0000;

    if ((protect & FIBF_SCRIPT))
        uprot |= 0111;
    /* The following three flags are low-active! */
    if (!(protect & FIBF_EXECUTE))
        uprot |= 0100;
    if (!(protect & FIBF_WRITE))
        uprot |= 0200;
    if (!(protect & FIBF_READ))
        uprot |= 0400;
    if ((protect & FIBF_GRP_EXECUTE))
        uprot |= 0010;
    if ((protect & FIBF_GRP_WRITE))
        uprot |= 0020;
    if ((protect & FIBF_GRP_READ))
        uprot |= 0040;
    if ((protect & FIBF_OTR_EXECUTE))
        uprot |= 0001;
    if ((protect & FIBF_OTR_WRITE))
        uprot |= 0002;
    if ((protect & FIBF_OTR_READ))
        uprot |= 0004;

    return uprot;
}


static uid_t __id_a2u(UWORD id)
{
    switch(id)
    {
        case (UWORD)-1:
            return 0;

        case (UWORD)-2:
            return (UWORD)-1;

        case 0:
            return (UWORD)-2;

        default:
            return id;
    }
}

/* The hash function code below is adapted from Bob Jenkins public domain hash
   function, see http://burtleburtle.net/bob/hash/doobs.html for details */

#if AROS_BIG_ENDIAN
# define HASH_LITTLE_ENDIAN 0
#else
# define HASH_LITTLE_ENDIAN 1
#endif

#define hashsize(n) ((uint32_t)1<<(n))
#define hashmask(n) (hashsize(n)-1)
#define rot(x,k) (((x)<<(k)) | ((x)>>(32-(k))))

#define mix(a,b,c) \
{ \
  a -= c;  a ^= rot(c, 4);  c += b; \
  b -= a;  b ^= rot(a, 6);  a += c; \
  c -= b;  c ^= rot(b, 8);  b += a; \
  a -= c;  a ^= rot(c,16);  c += b; \
  b -= a;  b ^= rot(a,19);  a += c; \
  c -= b;  c ^= rot(b, 4);  b += a; \
}

#define final(a,b,c) \
{ \
  c ^= b; c -= rot(b,14); \
  a ^= c; a -= rot(c,11); \
  b ^= a; b -= rot(a,25); \
  c ^= b; c -= rot(b,16); \
  a ^= c; a -= rot(c,4);  \
  b ^= a; b -= rot(a,14); \
  c ^= b; c -= rot(b,24); \
}

/*
 * hashlittle2() -- hash a variable-length key into two 32-bit values
 * k       : the key (the unaligned variable-length array of bytes)
 * length  : the length of the key, counting by bytes
 * pc      : IN: primary initval, OUT: primary hash
 * pb      : IN: secondary initval, OUT: secondary hash
 *
 * Returns two 32-bit hash values.  This is good enough for hash table
 * lookup with 2^^64 buckets, or if you want a second hash if you're not
 * happy with the first, or if you want a probably-unique 64-bit ID for
 * the key.  *pc is better mixed than *pb, so use *pc first.  If you want
 * a 64-bit value do something like "*pc + (((uint64_t)*pb)<<32)".
 */
static void hashlittle2(
  const void *key,       /* the key to hash */
  size_t      length,    /* length of the key */
  uint32_t   *pc,        /* IN: primary initval, OUT: primary hash */
  uint32_t   *pb)        /* IN: secondary initval, OUT: secondary hash */
{
  uint32_t a,b,c;                                          /* internal state */
  union { const void *ptr; size_t i; } u;     /* needed for Mac Powerbook G4 */

  /* Set up the internal state */
  a = b = c = 0xdeadbeef + ((uint32_t)length) + *pc;
  c += *pb;

  u.ptr = key;
  if (HASH_LITTLE_ENDIAN && ((u.i & 0x3) == 0)) {
    const uint32_t *k = (const uint32_t *)key;         /* read 32-bit chunks */
#ifdef VALGRIND
    const uint8_t  *k8;
#endif

    /*------ all but last block: aligned reads and affect 32 bits of (a,b,c) */
    while (length > 12)
    {
      a += k[0];
      b += k[1];
      c += k[2];
      mix(a,b,c);
      length -= 12;
      k += 3;
    }

    /*----------------------------- handle the last (probably partial) block */
    /*
     * "k[2]&0xffffff" actually reads beyond the end of the string, but
     * then masks off the part it's not allowed to read.  Because the
     * string is aligned, the masked-off tail is in the same word as the
     * rest of the string.  Every machine with memory protection I've seen
     * does it on word boundaries, so is OK with this.  But VALGRIND will
     * still catch it and complain.  The masking trick does make the hash
     * noticably faster for short strings (like English words).
     */
#ifndef VALGRIND

    switch(length)
    {
    case 12: c+=k[2]; b+=k[1]; a+=k[0]; break;
    case 11: c+=k[2]&0xffffff; b+=k[1]; a+=k[0]; break;
    case 10: c+=k[2]&0xffff; b+=k[1]; a+=k[0]; break;
    case 9 : c+=k[2]&0xff; b+=k[1]; a+=k[0]; break;
    case 8 : b+=k[1]; a+=k[0]; break;
    case 7 : b+=k[1]&0xffffff; a+=k[0]; break;
    case 6 : b+=k[1]&0xffff; a+=k[0]; break;
    case 5 : b+=k[1]&0xff; a+=k[0]; break;
    case 4 : a+=k[0]; break;
    case 3 : a+=k[0]&0xffffff; break;
    case 2 : a+=k[0]&0xffff; break;
    case 1 : a+=k[0]&0xff; break;
    case 0 : *pc=c; *pb=b; return;  /* zero length strings require no mixing */
    }

#else /* make valgrind happy */

    k8 = (const uint8_t *)k;
    switch(length)
    {
    case 12: c+=k[2]; b+=k[1]; a+=k[0]; break;
    case 11: c+=((uint32_t)k8[10])<<16;  /* fall through */
    case 10: c+=((uint32_t)k8[9])<<8;    /* fall through */
    case 9 : c+=k8[8];                   /* fall through */
    case 8 : b+=k[1]; a+=k[0]; break;
    case 7 : b+=((uint32_t)k8[6])<<16;   /* fall through */
    case 6 : b+=((uint32_t)k8[5])<<8;    /* fall through */
    case 5 : b+=k8[4];                   /* fall through */
    case 4 : a+=k[0]; break;
    case 3 : a+=((uint32_t)k8[2])<<16;   /* fall through */
    case 2 : a+=((uint32_t)k8[1])<<8;    /* fall through */
    case 1 : a+=k8[0]; break;
    case 0 : *pc=c; *pb=b; return;  /* zero length strings require no mixing */
    }

#endif /* !valgrind */

  } else if (HASH_LITTLE_ENDIAN && ((u.i & 0x1) == 0)) {
    const uint16_t *k = (const uint16_t *)key;         /* read 16-bit chunks */
    const uint8_t  *k8;

    /*--------------- all but last block: aligned reads and different mixing */
    while (length > 12)
    {
      a += k[0] + (((uint32_t)k[1])<<16);
      b += k[2] + (((uint32_t)k[3])<<16);
      c += k[4] + (((uint32_t)k[5])<<16);
      mix(a,b,c);
      length -= 12;
      k += 6;
    }

    /*----------------------------- handle the last (probably partial) block */
    k8 = (const uint8_t *)k;
    switch(length)
    {
    case 12: c+=k[4]+(((uint32_t)k[5])<<16);
             b+=k[2]+(((uint32_t)k[3])<<16);
             a+=k[0]+(((uint32_t)k[1])<<16);
             break;
    case 11: c+=((uint32_t)k8[10])<<16;     /* fall through */
    case 10: c+=k[4];
             b+=k[2]+(((uint32_t)k[3])<<16);
             a+=k[0]+(((uint32_t)k[1])<<16);
             break;
    case 9 : c+=k8[8];                      /* fall through */
    case 8 : b+=k[2]+(((uint32_t)k[3])<<16);
             a+=k[0]+(((uint32_t)k[1])<<16);
             break;
    case 7 : b+=((uint32_t)k8[6])<<16;      /* fall through */
    case 6 : b+=k[2];
             a+=k[0]+(((uint32_t)k[1])<<16);
             break;
    case 5 : b+=k8[4];                      /* fall through */
    case 4 : a+=k[0]+(((uint32_t)k[1])<<16);
             break;
    case 3 : a+=((uint32_t)k8[2])<<16;      /* fall through */
    case 2 : a+=k[0];
             break;
    case 1 : a+=k8[0];
             break;
    case 0 : *pc=c; *pb=b; return;  /* zero length strings require no mixing */
    }

  } else {                        /* need to read the key one byte at a time */
    const uint8_t *k = (const uint8_t *)key;

    /*--------------- all but the last block: affect some 32 bits of (a,b,c) */
    while (length > 12)
    {
      a += k[0];
      a += ((uint32_t)k[1])<<8;
      a += ((uint32_t)k[2])<<16;
      a += ((uint32_t)k[3])<<24;
      b += k[4];
      b += ((uint32_t)k[5])<<8;
      b += ((uint32_t)k[6])<<16;
      b += ((uint32_t)k[7])<<24;
      c += k[8];
      c += ((uint32_t)k[9])<<8;
      c += ((uint32_t)k[10])<<16;
      c += ((uint32_t)k[11])<<24;
      mix(a,b,c);
      length -= 12;
      k += 12;
    }

    /*-------------------------------- last block: affect all 32 bits of (c) */
    switch(length)                   /* all the case statements fall through */
    {
    case 12: c+=((uint32_t)k[11])<<24;
    case 11: c+=((uint32_t)k[10])<<16;
    case 10: c+=((uint32_t)k[9])<<8;
    case 9 : c+=k[8];
    case 8 : b+=((uint32_t)k[7])<<24;
    case 7 : b+=((uint32_t)k[6])<<16;
    case 6 : b+=((uint32_t)k[5])<<8;
    case 5 : b+=k[4];
    case 4 : a+=((uint32_t)k[3])<<24;
    case 3 : a+=((uint32_t)k[2])<<16;
    case 2 : a+=((uint32_t)k[1])<<8;
    case 1 : a+=k[0];
             break;
    case 0 : *pc=c; *pb=b; return;  /* zero length strings require no mixing */
    }
  }

  final(a,b,c);
  *pc=c; *pb=b;
}

static void __fill_statbuffer(
    struct stat          *sb,
    char                 *buffer,
    struct FileInfoBlock *fib,
    int                  fallback_to_defaults,
    BPTR                 lock,
    struct MsgPort       *port)
{
    uint64_t hash;
    uint32_t pc = 1, pb = 1; /* initial hash values */

    if (buffer)
    {
        hashlittle2(buffer, strlen((char*) buffer), &pc, &pb);
        hash = pc + (((uint64_t)pb)<<32);
    }
    else
        hash = fib->fib_ObjectKey;

    if(fallback_to_defaults)
    {
        /* Empty file, not protected, as old as it can be... */
        fib->fib_Size64 = 0;
        fib->fib_NumBlocks64 = 0;
        fib->fib_Date.ds_Days = 0;
        fib->fib_Date.ds_Minute = 0;
        fib->fib_Date.ds_Tick = 0;
        fib->fib_OwnerUID = 0;
        fib->fib_OwnerGID = 0;
        fib->fib_Protection = 0;
        /* Most probable value */
        fib->fib_DirEntryType = ST_PIPEFILE;
    }

    /* The handler's port: a lock, a file handle and a name all lead to it,
       so stat(), fstat() and lstat() agree without asking the handler. */
    sb->st_dev     = (dev_t) port;
    sb->st_ino     = hash;    /* hash value will be truncated if st_ino size is
                                 smaller than uint64_t, but it's ok */
    sb->st_size    = (off_t)fib->fib_Size64;
    sb->st_atime   =
    sb->st_ctime   =
    sb->st_mtime   = (fib->fib_Date.ds_Days * 24*60 + fib->fib_Date.ds_Minute + __stdc_gmtoffset()) * 60 +
                      fib->fib_Date.ds_Tick / TICKS_PER_SECOND + OFFSET_FROM_1970;
    /* FIXME: Update to properly handle the struct timespec fields
       st_atim, st_mtim and st_ctim */
    sb->st_atim.tv_nsec =
    sb->st_ctim.tv_nsec =
    sb->st_mtim.tv_nsec = (fib->fib_Date.ds_Tick % TICKS_PER_SECOND) *
                          (1000000000L / TICKS_PER_SECOND);
    sb->st_uid     = __id_a2u(fib->fib_OwnerUID);
    sb->st_gid     = __id_a2u(fib->fib_OwnerGID);
    sb->st_mode    = __prot_a2u(fib->fib_Protection);

    sb->st_blksize = stat_blocksize(port, lock);
    if (!sb->st_blksize)
        sb->st_blksize = 1024;
    if(fib->fib_Size64 > 0 && sb->st_blksize > 0)
        sb->st_blocks =
            (1 + ((QUAD) fib->fib_Size64 - 1) / sb->st_blksize) *
            (sb->st_blksize / 512);
    else
        sb->st_blocks  = 0;

    switch (fib->fib_DirEntryType)
    {
        case ST_PIPEFILE:
            /* The PIPE: handler answers Examine with ST_PIPEFILE: a FIFO,
               as pipe() makes. An object that could not be examined at all
               (a console) got ST_PIPEFILE above as a guess: a character
               device. */
            sb->st_mode |= fallback_to_defaults ? S_IFCHR : S_IFIFO;
            break;

        case ST_ROOT:
        case ST_USERDIR:
        case ST_LINKDIR:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFDIR;
            break;

        case ST_SOFTLINK:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFLNK;
            break;

        case ST_FILE:
        case ST_LINKFILE:
        default:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFREG;
    }
}

static void __fill_stat64buffer(
    struct stat64          *sb,
    char                 *buffer,
    struct FileInfoBlock *fib,
    int                  fallback_to_defaults,
    BPTR                 lock,
    struct MsgPort       *port)
{
    uint64_t hash;
    uint32_t pc = 1, pb = 1; /* initial hash values */

    if (buffer)
    {
        hashlittle2(buffer, strlen((char*) buffer), &pc, &pb);
        hash = pc + (((uint64_t)pb)<<32);
    }
    else
        hash = fib->fib_ObjectKey;

    if(fallback_to_defaults)
    {
        /* Empty file, not protected, as old as it can be... */
        fib->fib_Size64 = 0;
        fib->fib_NumBlocks64 = 0;
        fib->fib_Date.ds_Days = 0;
        fib->fib_Date.ds_Minute = 0;
        fib->fib_Date.ds_Tick = 0;
        fib->fib_OwnerUID = 0;
        fib->fib_OwnerGID = 0;
        fib->fib_Protection = 0;
        /* Most probable value */
        fib->fib_DirEntryType = ST_PIPEFILE;
    }

    /* The handler's port: a lock, a file handle and a name all lead to it,
       so stat(), fstat() and lstat() agree without asking the handler. */
    sb->st_dev     = (dev_t) port;
    sb->st_ino     = hash;    /* hash value will be truncated if st_ino size is
                                 smaller than uint64_t, but it's ok */
    sb->st_size    = (__off64_t)fib->fib_Size64;
    sb->st_atime   =
    sb->st_ctime   =
    sb->st_mtime   = (fib->fib_Date.ds_Days * 24*60 + fib->fib_Date.ds_Minute + __stdc_gmtoffset()) * 60 +
                      fib->fib_Date.ds_Tick / TICKS_PER_SECOND + OFFSET_FROM_1970;
    /* FIXME: Update to properly handle the struct timespec fields
       st_atim, st_mtim and st_ctim */
    sb->st_atim.tv_nsec =
    sb->st_ctim.tv_nsec =
    sb->st_mtim.tv_nsec = (fib->fib_Date.ds_Tick % TICKS_PER_SECOND) *
                          (1000000000L / TICKS_PER_SECOND);

    sb->st_uid     = __id_a2u(fib->fib_OwnerUID);
    sb->st_gid     = __id_a2u(fib->fib_OwnerGID);
    sb->st_mode    = __prot_a2u(fib->fib_Protection);

    sb->st_blksize = stat_blocksize(port, lock);
    if (!sb->st_blksize)
        sb->st_blksize = 1024;
    if(fib->fib_Size64 > 0 && sb->st_blksize > 0)
        sb->st_blocks =
            (1 + ((QUAD) fib->fib_Size64 - 1) / sb->st_blksize) *
            (sb->st_blksize / 512);
    else
        sb->st_blocks  = 0;

    switch (fib->fib_DirEntryType)
    {
        case ST_PIPEFILE:
            /* The PIPE: handler answers Examine with ST_PIPEFILE: a FIFO,
               as pipe() makes. An object that could not be examined at all
               (a console) got ST_PIPEFILE above as a guess: a character
               device. */
            sb->st_mode |= fallback_to_defaults ? S_IFCHR : S_IFIFO;
            break;

        case ST_ROOT:
        case ST_USERDIR:
        case ST_LINKDIR:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFDIR;
            break;

        case ST_SOFTLINK:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFLNK;
            break;

        case ST_FILE:
        case ST_LINKFILE:
        default:
            sb->st_nlink = 1;
            sb->st_mode |= S_IFREG;
    }
}
