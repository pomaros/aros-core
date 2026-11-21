/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    A task can call a program through a borrowed stdc base without opening
    one of its own. Keep that task's error cell on its Exec memory list.
*/
#include <exec/lists.h>
#include <exec/memory.h>
#include <proto/exec.h>
#define __TASK_NOLIBBASE__
#include <proto/task.h>
#include <string.h>

#include "__stdc_intbase.h"

#define ERROR_NODE_NAME "stdc.library thread errno"

struct TaskErrorEntry
{
    struct StdCErrnoState state;
    char name[sizeof(ERROR_NODE_NAME)];
};

/* A raw task may outlive the library opener it borrowed. Keeping both the
   name and state in the task's own allocation leaves no library pointer or
   occupied task.resource slot at expunge. Exec claims the MemList at exit. */
struct StdCErrnoState *__stdc_unbound_errno(BOOL create)
{
    struct Task *task = FindTask(NULL);
    struct MemList *ml;
    struct TaskErrorEntry *entry;

    struct StdCErrnoState *state = NULL;

    /* Other Exec MemLists may have an uninitialized ln_Name. Identify our
       allocation before inspecting the tag stored inside it. */
    Forbid();
    ForeachNode(&task->tc_MemEntry, ml)
    {
        if (ml->ml_NumEntries != 1 || ml->ml_ME[0].me_Length != sizeof(*entry))
            continue;
        entry = ml->ml_ME[0].me_Addr;
        if (entry && (APTR)ml->ml_Node.ln_Name == (APTR)entry->name &&
            !memcmp(entry->name, ERROR_NODE_NAME, sizeof(entry->name)))
        {
            state = &entry->state;
            break;
        }
    }
    Permit();
    if (state || !create)
        return state;

    struct MemList tmpl;
    tmpl.ml_NumEntries = 1;
    tmpl.ml_ME[0].me_Reqs = MEMF_PUBLIC | MEMF_CLEAR;
    tmpl.ml_ME[0].me_Length = sizeof(*entry);
    ml = NewAllocEntry(&tmpl, NULL);
    if (!ml)
        return NULL;
    entry = ml->ml_ME[0].me_Addr;
    memcpy(entry->name, ERROR_NODE_NAME, sizeof(entry->name));
    entry->state.task_owned = TRUE;
    ml->ml_Node.ln_Name = (STRPTR)entry->name;
    Forbid();
    AddHead(&task->tc_MemEntry, &ml->ml_Node);
    Permit();
    return &entry->state;
}

int *__stdc_threaderrnoptr(void)
{
    struct StdCIntBase *base = (struct StdCIntBase *)__aros_getbase_StdCBase();
    struct Library *TaskResBase = base->StdCBase._errno_task_resource;
    struct StdCErrnoState *state = NULL;
    if (TaskResBase && base->StdCBase._errno_slot > 0)
        state = (APTR)GetTaskStorageSlot(base->StdCBase._errno_slot);
    if (!state && TaskResBase)
        state = __stdc_unbound_errno(TRUE);
    return state ? &state->error : &base->fallback_errno;
}
