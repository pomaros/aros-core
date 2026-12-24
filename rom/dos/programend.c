/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1. */
#include <dos/programend.h>
#include <proto/exec.h>
#include "dos_intern.h"

/* <dos/programend.h> says what the end of a program is. The list lives in the
 * frame that started the program (CallEntry(), exit.c), and only its own
 * Process touches it: there is nothing to lock. FALSE: the calling Task is
 * not a Process running a program, or this CPU's CallEntry() (m68k, in
 * assembler) keeps no list. */
AROS_LH1(BOOL, AddProgramEndHook,
    AROS_LHA(struct ProgramEndHook *, hook, A0),
    struct DosLibrary *, DOSBase, 233, Dos)
{
    AROS_LIBFUNC_INIT
#ifndef __mc68000__
    struct Process *me = (struct Process *)FindTask(NULL);
    struct MinList *hooks;

    if (!hook || !hook->ph_Entry || me->pr_Task.tc_Node.ln_Type != NT_PROCESS
        || !(hooks = __dos_program_end_hooks(me)))
        return FALSE;
    AddHead((struct List *)hooks, (struct Node *)&hook->ph_Node);
    return TRUE;
#else
    (void)hook;
    return FALSE;
#endif
    AROS_LIBFUNC_EXIT
}

/* Unlink a hook whose program has not ended, in the Process that added it. */
AROS_LH1(void, RemProgramEndHook,
    AROS_LHA(struct ProgramEndHook *, hook, A0),
    struct DosLibrary *, DOSBase, 234, Dos)
{
    AROS_LIBFUNC_INIT
    if (hook)
        Remove((struct Node *)&hook->ph_Node);
    AROS_LIBFUNC_EXIT
}
