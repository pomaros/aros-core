/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The program a descriptor belongs to, and its end.
*/

#ifndef FD_POLL_HOST_FIXTURE
#include <aros/libcall.h>
#include <proto/exec.h>
#include <proto/task.h>
#include <errno.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE
#endif

ULONG fd_current_program(struct fd_base *base)
{
    return base->fd_ProgramSlot > 0 ?
        (ULONG)GetTaskStorageSlot(base->fd_ProgramSlot) : 0;
}

AROS_LH0(ULONG, FD_NewProgram,
    struct fd_base *, FDBase, 25, FD)
{
    AROS_LIBFUNC_INIT
    ULONG program;

    ObtainSemaphore(&FDBase->fd_Lock);
    if (++FDBase->fd_LastProgram == 0)
        ++FDBase->fd_LastProgram;
    program = FDBase->fd_LastProgram;
    ReleaseSemaphore(&FDBase->fd_Lock);
    return program;
    AROS_LIBFUNC_EXIT
}

AROS_LH2(BOOL, FD_EnterProgram,
    AROS_LHA(ULONG, program, D0),
    AROS_LHA(ULONG *, previous, A0),
    struct fd_base *, FDBase, 26, FD)
{
    AROS_LIBFUNC_INIT
    ULONG old = fd_current_program(FDBase);

    if (FDBase->fd_ProgramSlot <= 0 ||
        !SetTaskStorageSlot(FDBase->fd_ProgramSlot, program))
        return FALSE;
    if (previous)
        *previous = old;
    return TRUE;
    AROS_LIBFUNC_EXIT
}

/*
    A number of the program may be closed at the same time by whoever else
    has it. So its data is leased under the lock it was found under, and the
    lease goes back after the owner's close: a close that loses the race
    finds that the number no longer leads to that data, which still exists.
*/
AROS_LH1(ULONG, FD_EndProgram,
    AROS_LHA(ULONG, program, D0),
    struct fd_base *, FDBase, 27, FD)
{
    AROS_LIBFUNC_INIT
    ULONG fd, closed = 0;

    if (!program)
        return 0;
    ObtainSemaphore(&FDBase->fd_Lock);
    for (fd = 0; fd < FDBase->fd_Slots; fd++)
    {
        /* The table may move while the lock is given up below. */
        fd_entry *entry = &FDBase->fd_Table[fd];
        fd_owner_t owner = entry->owner;
        const struct fd_hooks *hooks;
        struct fd_lease lease = { 0 };
        LONG error = 0, failed;
        APTR data;

        if (owner == FD_OWNER_NONE || (entry->state & FD_ENTRY_CLOSING) ||
            (entry->program != program && !(entry->state & FD_ENTRY_LEFT)))
            continue;
        hooks = FDBase->fd_OwnerHooks[owner];
        if (!hooks || hooks->fdh_Version < 3 || !(hooks->fdh_Flags & FDHF_PROGRAM) ||
            !hooks->fdh_close)
            continue;
        if (fd_acquire(FDBase, fd, &lease))
        {
            entry->state |= FD_ENTRY_LEFT;
            continue;
        }
        /* One try each: a close that fails must not be found again. */
        data = entry->data;
        entry->program = 0;
        entry->state = FD_ENTRY_CLOSING;
        ReleaseSemaphore(&FDBase->fd_Lock);
        failed = lease.hooks->fdh_close(lease.data, fd, &error);
        ObtainSemaphore(&FDBase->fd_Lock);
        /* Refused: the number stays, open to all again. The lease keeps the
           data's address from being used for another. */
        entry = &FDBase->fd_Table[fd];
        if (failed && entry->owner == owner && entry->data == data)
            entry->state &= ~FD_ENTRY_CLOSING;
        ReleaseSemaphore(&FDBase->fd_Lock);
        if (fd_release(FDBase, &lease))
            failed = -1;
        if (!failed)
            closed++;
        ObtainSemaphore(&FDBase->fd_Lock);
    }
    ReleaseSemaphore(&FDBase->fd_Lock);
    return closed;
    AROS_LIBFUNC_EXIT
}

AROS_LH1(LONG, FD_Adopt,
    AROS_LHA(LONG, fd, D0),
    struct fd_base *, FDBase, 28, FD)
{
    AROS_LIBFUNC_INIT
    ULONG program = fd_current_program(FDBase);
    LONG error = EBADF;

    ObtainSemaphore(&FDBase->fd_Lock);
    if (fd >= 0 && (ULONG)fd < FDBase->fd_Slots &&
        FDBase->fd_Table[fd].owner != FD_OWNER_NONE &&
        !(FDBase->fd_Table[fd].state & FD_ENTRY_CLOSING))
    {
        FDBase->fd_Table[fd].program = program;
        FDBase->fd_Table[fd].state = 0;
        error = 0;
    }
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;
    AROS_LIBFUNC_EXIT
}
