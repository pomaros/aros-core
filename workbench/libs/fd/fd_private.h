#ifndef FD_PRIVATE_H
#define FD_PRIVATE_H

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
*/

#include <exec/libraries.h>
#include <exec/semaphores.h>

#include <libraries/fd.h>

struct fd_retention;

typedef struct fd_entry {
    fd_owner_t owner;
    APTR data;
    struct fd_retention *retention;
    ULONG references; /* independent descriptor tables retaining this number */
    ULONG program;    /* FD_NewProgram() identity it was made for, or 0 */
} fd_entry;

struct fd_base {
    struct Library fd_LibNode;
    struct SignalSemaphore fd_Lock;
    fd_entry *fd_Table;
    ULONG fd_Slots;
    const struct fd_hooks *fd_OwnerHooks[FD_OWNER_MAX];
    ULONG fd_OwnerUsers[FD_OWNER_MAX];
    ULONG fd_LastProgram;
    LONG fd_ProgramSlot; /* task storage: the program a task works for */
};

extern const struct fd_hooks fd_buffer_hooks;
extern const struct fd_hooks fd_event_hooks;

/* The program the calling task works for, or 0. */
ULONG fd_current_program(struct fd_base *base);

#endif /* FD_PRIVATE_H */
