/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
*/

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/task.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE

APTR TaskResBase;

static int FD_Init(LIBBASETYPEPTR LIBBASE)
{
    ULONG i;

    InitSemaphore(&LIBBASE->fd_Lock);
    LIBBASE->fd_Table = NULL;
    LIBBASE->fd_Slots = 0;

    for (i = 0; i < FD_OWNER_MAX; i++)
    {
        LIBBASE->fd_OwnerHooks[i] = NULL;
        LIBBASE->fd_OwnerUsers[i] = 0;
    }

    LIBBASE->fd_LastProgram = 0;
    /* Without a slot no descriptor has a program: all work as before 55. */
    TaskResBase = OpenResource("task.resource");
    LIBBASE->fd_ProgramSlot = TaskResBase ? AllocTaskStorageSlot() : 0;

    LIBBASE->fd_OwnerHooks[FD_OWNER_BUFFER] = &fd_buffer_hooks;
    LIBBASE->fd_OwnerHooks[FD_OWNER_EVENT] = &fd_event_hooks;
    return TRUE;
}

static int FD_Expunge(LIBBASETYPEPTR LIBBASE)
{
    if (LIBBASE->fd_Table)
        FreeVec(LIBBASE->fd_Table);

    LIBBASE->fd_Table = NULL;
    LIBBASE->fd_Slots = 0;
    if (LIBBASE->fd_ProgramSlot > 0)
        FreeTaskStorageSlot(LIBBASE->fd_ProgramSlot);
    LIBBASE->fd_ProgramSlot = 0;

    return TRUE;
}

ADD2INITLIB(FD_Init, 0)
ADD2EXPUNGELIB(FD_Expunge, 0)
