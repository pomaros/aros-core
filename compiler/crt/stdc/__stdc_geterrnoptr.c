/*
    Copyright (C) 2012-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    Linked clients and shared modules select the same native task error cell.
*/
#include <libraries/stdc.h>
#include <proto/task.h>
#include <proto/stdc.h>

/* Not part of stdc.static: a freestanding link has no errno of its own. */
int *__stdc_geterrnoptr(void)
{
    struct StdCBase *base = __aros_getbase_StdCBase();
    struct Library *TaskResBase = base->_errno_task_resource;
    int *cell = TaskResBase && base->_errno_slot > 0
        ? (int *)GetTaskStorageSlot(base->_errno_slot) : NULL;
    return cell ? cell : __stdc_threaderrnoptr();
}
