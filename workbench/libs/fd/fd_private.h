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
    ULONG state;      /* FD_ENTRY_#? */
} fd_entry;

/* The end of its program is closing it: nobody can adopt it any more. */
#define FD_ENTRY_CLOSING 0x1
/* Its program ended and could not close it for want of memory: the next
   program to end closes it. */
#define FD_ENTRY_LEFT    0x2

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

/* FD_Acquire() and FD_Release(), for the library's own use. The caller may
   hold fd_Lock around fd_acquire() only: the last fd_release() can run the
   owner's code. */
LONG fd_acquire(struct fd_base *base, LONG fd, struct fd_lease *lease);
LONG fd_release(struct fd_base *base, struct fd_lease *lease);

/* The program the calling task works for, or 0. */
ULONG fd_current_program(struct fd_base *base);

#endif /* FD_PRIVATE_H */
