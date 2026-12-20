/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#include "pager_io.h"
#include <dos/dos64.h>
#include <proto/dos.h>

BPTR DosPagerRetain(BPTR source)
{
    if (!source) return BNULL;
    BPTR lock = DupLockFromFH(source);
    if (!lock) return BNULL;
    BPTR file = OpenFromLock(lock);
    if (!file) {
        LONG error = IoErr();
        UnLock(lock);
        SetIoErr(error);
    }
    return file;
}

int DosPagerReadAt(void *context, uint64_t position, void *target, size_t count,
    size_t *actual)
{
    if (!context || !*(BPTR *)context || !actual || !target || !count ||
        count > INT32_MAX || position > (uint64_t)INT64_MAX - count)
        return 0;
    struct FileHandle *fh = BADDR(*(BPTR *)context);
    if (!fh->fh_Type) return 0;
    /* The pager worker sends a packet and blocks until the handler replies.
     * target is the resident, unpublished page alias. Do not retain a pointer
     * into a faulting task, or fall back to seeking its stream. */
    QUAD at = position;
    SetIoErr(0);
    SIPTR got = DoPkt(fh->fh_Type, ACTION_READ_AT64, fh->fh_Arg1,
        (SIPTR)target, (SIPTR)count, (SIPTR)&at, 0);
    if (got < 0 || (!got && IoErr()) || (size_t)got > count) return 0;
    *actual = got;
    return 1;
}
