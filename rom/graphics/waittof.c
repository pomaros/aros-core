/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <proto/exec.h>
#include <exec/tasks.h>
#include <graphics/gfxbase.h>

#include "graphics_intern.h"

/*****************************************************************************

    NAME */

        AROS_LH0(VOID, WaitTOF,

/*  SYNOPSIS */

/*  LOCATION */
        struct GfxBase *, GfxBase, 45, Graphics)

/*  FUNCTION

    Wait for vertical blank.

    INPUTS

    RESULT

    Adds the task to the TOF queue; it will be signalled when the vertical
    blank interrupt occurs.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

    HISTORY

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    struct TOFWait local, *rec;
    ULONG uses, taken = 0;
    BOOL settle;

    /*
     * Cleared before the record is queued: the VBlank server signals only
     * tasks it finds on the queue, so its signal cannot be the one that is
     * cleared here, and it stays set until Wait() takes it, whether it
     * comes before Wait() is entered or after.
     */
    SetSignal(0, SIGF_SINGLE);

    Disable();
    gfx_LockTOF(GfxBase);

    rec = (struct TOFWait *)REMHEAD(&PrivGBase(GfxBase)->tof_free);
    if (!rec)
    {
        /*
         * One more record, for good. Without memory the record is in this
         * stack, with the limits described below.
         */
        gfx_UnlockTOF(GfxBase);
        Enable();

        rec = AllocMem(sizeof(struct TOFWait), MEMF_PUBLIC | MEMF_CLEAR);
        if (rec)
            rec->tw_Pooled = TRUE;
        else
        {
            rec = &local;
            rec->tw_Uses = 0;
            rec->tw_Pooled = FALSE;
        }
        /* The allocation may have used the signal */
        SetSignal(0, SIGF_SINGLE);

        Disable();
        gfx_LockTOF(GfxBase);
    }

    /*
     * The server wakes the tasks that queued before the VBlank it serves;
     * tw_Frame tells it which those are.
     */
    rec->tw_Task = FindTask(NULL);
    rec->tw_Frame = GfxBase->VBCounter;
    uses = rec->tw_Uses;
    ADDTAIL(&GfxBase->TOF_WaitQ, rec);
    gfx_UnlockTOF(GfxBase);

    /*
     * The record has to be off the queue before this function returns, or
     * before the task is gone. Three take it off, all under the lock:
     *  - the VBlank server (TOF_VBlank()), before it signals the task;
     *  - this task, below, when something else than the server woke it;
     *  - TOF_TaskRemoved(), when another task removes this one while it
     *    sleeps here.
     * The server signals a task once. A task whose exception code uses up
     * SIGF_SINGLE after the server has sent it (a wait for a semaphore, or
     * WaitTOF() itself) does not return from here.
     *
     * What is not covered: a task that another task removes while it runs,
     * and that comes here between that call and the moment exec stops it;
     * a task that is removed without task.resource; and one whose exception
     * code leaves this function without returning from it. Their record
     * stays queued until the next VBlank. The server then signals its task
     * once: a task that still exists finds SIGF_SINGLE set without reason,
     * for one that is gone Signal() reads and writes memory that may have
     * another use. A record in the stack of such a task is in addition
     * followed and written as part of the queue, by the server and by
     * TOF_TaskRemoved() for every task removed until then, although the
     * memory may have another use.
     *
     * Wait() lets the interrupts of this CPU in again while the task
     * sleeps. The lock is not held across it: the server needs it.
     */
    Wait(SIGF_SINGLE);

    gfx_LockTOF(GfxBase);
    settle = (rec->tw_Uses != uses);
    if (settle)
    {
        /* The server took the record. It may not have signalled yet. */
        taken = PrivGBase(GfxBase)->tof_taken;
    }
    else
    {
        /* The server has not seen the record, and will not signal for it */
        gfx_TakeTOFWait(GfxBase, rec);
    }
    gfx_UnlockTOF(GfxBase);

    if (settle)
    {
        /*
         * Once the server's signal has been sent: if something else woke
         * the task first, the signal came after Wait() had returned and is
         * still set. It belongs to this call and must not be left for the
         * next user of SIGF_SINGLE.
         */
        gfx_SettleTOF(GfxBase, taken);
        SetSignal(0, SIGF_SINGLE);
    }

    Enable();
#else
    struct Node wait;  /* We cannot use the task's node here as that is
                          used to queue the task in Wait() */

    wait.ln_Name = (char *)FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);

    Disable();

    AddTail((struct List *)&GfxBase->TOF_WaitQ, (struct Node *)&wait);
    Wait(SIGF_SINGLE);
    Remove((struct Node *)&wait);

    Enable();
#endif

    AROS_LIBFUNC_EXIT

} /* WaitTOF */
