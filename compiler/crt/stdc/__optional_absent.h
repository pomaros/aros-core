/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License, version 1.1.
*/
#ifndef ___OPTIONAL_ABSENT_H
#define ___OPTIONAL_ABSENT_H

#include <exec/libraries.h>
#include <resources/task_refusal.h>
#include <proto/exec.h>
#include <proto/task.h>

/*
 * A library the C library can do without was not there, and the caller has
 * its way on without it. OpenLibrary() has recorded the failure with the
 * task (resources/task_refusal.h); take it back out, so that a program which
 * ends in failure for a reason of its own is not said to have lacked the
 * library.
 */
static inline void __optional_absent(const char *name, ULONG version)
{
    APTR TaskResBase = OpenResource("task.resource");
    struct TaskRefusal note;
    ULONG i;

    if (TaskResBase == NULL || ((struct Library *)TaskResBase)->lib_Version < 3)
        return;

    note.tr_Kind = TRK_LIBRARY;
    note.tr_Repeat = 0;
    note.tr_Code = 0;
    note.tr_Flags = TRF_HANDLED;
    note.tr_Arg1 = version;
    note.tr_Arg2 = 0;
    for (i = 0; i < TASK_REFUSAL_NAME - 1 && name[i]; i++)
        note.tr_Name[i] = name[i];
    for (; i < TASK_REFUSAL_NAME; i++)
        note.tr_Name[i] = 0;
    NoteTaskRefusal(&note);
}

#endif /* ___OPTIONAL_ABSENT_H */
