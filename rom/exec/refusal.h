/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 */
#ifndef EXEC_REFUSAL_H
#define EXEC_REFUSAL_H

/* The per-task record of what the system refused (resources/task_refusal.h).
 * It lives in IntETask and only its own task touches it, so there is no lock:
 * call these for the running task, from task context. */

#include <exec/tasks.h>
#include <resources/task_refusal.h>

#include "etask.h"

static inline struct IntETask *refusal_Record(struct Task *task)
{
    if (!task || !(task->tc_Flags & TF_ETASK))
        return NULL;
    return GetIntETask(task);
}

static inline BOOL refusal_Same(const struct TaskRefusal *a, const struct TaskRefusal *b)
{
    ULONG i;

    if (a->tr_Kind != b->tr_Kind || a->tr_Code != b->tr_Code)
        return FALSE;
    /* A program that retries with a smaller size is still the same refusal. */
    if (a->tr_Kind == TRK_MEMORY)
        return a->tr_Arg2 == b->tr_Arg2;
    if (a->tr_Arg1 != b->tr_Arg1)
        return FALSE;
    for (i = 0; i < TASK_REFUSAL_NAME; i++)
    {
        if (a->tr_Name[i] != b->tr_Name[i])
            return FALSE;
        if (!a->tr_Name[i])
            break;
    }
    return TRUE;
}

static inline void refusal_SetName(struct TaskRefusal *refusal, const char *name)
{
    ULONG i = 0;

    if (name)
        for (; i < TASK_REFUSAL_NAME - 1 && name[i]; i++)
            refusal->tr_Name[i] = name[i];
    for (; i < TASK_REFUSAL_NAME; i++)
        refusal->tr_Name[i] = 0;
}

/* The task went on without it: take the newest record of the same refusal out. */
static inline void refusal_Forget(struct IntETask *iet, const struct TaskRefusal *refusal)
{
    ULONG held = iet->iet_RefusalCount, i, j;
    ULONG base = iet->iet_RefusalNext + TASK_REFUSAL_COUNT - held;  /* the oldest, before the modulo */

    for (i = held; i-- > 0; )
    {
        if (!refusal_Same(&iet->iet_Refusal[(base + i) % TASK_REFUSAL_COUNT], refusal))
            continue;
        /* The newer ones move one place down */
        for (j = i; j + 1 < held; j++)
            iet->iet_Refusal[(base + j) % TASK_REFUSAL_COUNT] =
                iet->iet_Refusal[(base + j + 1) % TASK_REFUSAL_COUNT];
        iet->iet_RefusalCount = held - 1;
        iet->iet_RefusalNext = (base + held - 1) % TASK_REFUSAL_COUNT;
        return;
    }
}

static inline void refusal_Note(struct Task *task, const struct TaskRefusal *refusal)
{
    struct IntETask *iet = refusal_Record(task);
    struct TaskRefusal *slot;

    if (!iet || !refusal->tr_Kind)
        return;
    if (refusal->tr_Flags & TRF_HANDLED)
    {
        refusal_Forget(iet, refusal);
        return;
    }
    if (iet->iet_RefusalCount)
    {
        slot = &iet->iet_Refusal[(iet->iet_RefusalNext + TASK_REFUSAL_COUNT - 1) % TASK_REFUSAL_COUNT];
        if (refusal_Same(slot, refusal))
        {
            if (slot->tr_Repeat < 255)
                slot->tr_Repeat++;
            return;
        }
    }
    slot = &iet->iet_Refusal[iet->iet_RefusalNext];
    slot->tr_Kind = refusal->tr_Kind;
    slot->tr_Repeat = 0;
    slot->tr_Code = refusal->tr_Code;
    slot->tr_Flags = refusal->tr_Flags;
    slot->tr_Arg1 = refusal->tr_Arg1;
    slot->tr_Arg2 = refusal->tr_Arg2;
    refusal_SetName(slot, refusal->tr_Name);
    iet->iet_RefusalNext = (iet->iet_RefusalNext + 1) % TASK_REFUSAL_COUNT;
    if (iet->iet_RefusalCount < TASK_REFUSAL_COUNT)
        iet->iet_RefusalCount++;
}

/* Oldest first. Returns how many the task holds, even when the buffer is smaller. */
static inline ULONG refusal_Read(struct Task *task, struct TaskRefusal *buffer, ULONG count, BOOL clear)
{
    struct IntETask *iet = refusal_Record(task);
    ULONG held, i, first;

    if (!iet)
        return 0;
    held = iet->iet_RefusalCount;
    first = (iet->iet_RefusalNext + TASK_REFUSAL_COUNT - held) % TASK_REFUSAL_COUNT;
    for (i = 0; buffer && i < held && i < count; i++)
        buffer[i] = iet->iet_Refusal[(first + i) % TASK_REFUSAL_COUNT];
    if (clear)
    {
        iet->iet_RefusalCount = 0;
        iet->iet_RefusalNext = 0;
    }
    return held;
}

#endif
