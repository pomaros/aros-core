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
        APTR data = entry->data;
        LONG error = 0;

        if (owner == FD_OWNER_NONE || entry->program != program)
            continue;
        hooks = FDBase->fd_OwnerHooks[owner];
        if (!hooks || hooks->fdh_Version < 3 || !(hooks->fdh_Flags & FDHF_PROGRAM) ||
            !hooks->fdh_close || FDBase->fd_OwnerUsers[owner] == (ULONG)~0U)
            continue;
        /* One try each: a close that fails must not be found again. */
        entry->program = 0;
        /* The provider stays through its close, which takes this lock and
           checks that the number still leads to data. */
        FDBase->fd_OwnerUsers[owner]++;
        ReleaseSemaphore(&FDBase->fd_Lock);
        if (hooks->fdh_close(data, fd, &error) == 0)
            closed++;
        ObtainSemaphore(&FDBase->fd_Lock);
        FDBase->fd_OwnerUsers[owner]--;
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
        FDBase->fd_Table[fd].owner != FD_OWNER_NONE)
    {
        FDBase->fd_Table[fd].program = program;
        error = 0;
    }
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;
    AROS_LIBFUNC_EXIT
}
