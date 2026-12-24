/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1. */
#ifndef DOS_PROGRAMEND_H
#define DOS_PROGRAMEND_H
#include <exec/types.h>
#include <exec/nodes.h>

/* What a library does when the program that runs in the calling Process is
 * over: main() has returned, or Exit() was called, the program closed what it
 * opened, and its code will not run again. The program is what
 * CreateNewProc() or RunCommand() started last in this Process, so a Shell's
 * command ends with the command, not with the Shell.
 *
 * The caller owns the structure. AddProgramEndHook() links it, and
 * RemProgramEndHook() unlinks it, in the Process that added it, before that
 * program ends. ph_Entry is called once, in that Process, on its stack, the
 * hook added last first; the hook is no longer linked then, and its memory
 * may be freed from there. ph_Entry may call DOS and wait. */
struct ProgramEndHook {
    struct MinNode ph_Node;
    void (*ph_Entry)(APTR data);
    APTR ph_Data;
};
#endif
