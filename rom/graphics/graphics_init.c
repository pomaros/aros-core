/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Graphics library
*/

#include <aros/debug.h>

#include <exec/resident.h>
#include <proto/exec.h>
#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <aros/config.h>
#include <hardware/intbits.h>
#include <dos/dos.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <graphics/gfxbase.h>
#include <graphics/text.h>
#include <graphics/regions.h>
#include <proto/graphics.h>
#if defined(__AROSEXEC_SMP__)
#include <proto/task.h>
#include <resources/task.h>
#endif
#include <utility/utility.h>

#include "graphics_intern.h"
#include "default_font.h"

#include LC_LIBDEFS_FILE

#include <stdio.h>

extern int  driver_init(struct GfxBase *);
extern void driver_GetMethodBases(struct GfxBase *);
extern void driver_expunge(struct GfxBase *);

AROS_INTP(TOF_VBlank);

#ifndef SYSFONTNAME
#   define SYSFONTNAME  "topaz.font"
#endif

BOOL InitROMFont(struct GfxBase *);

/*
 * Reply the two messages of a DBufInfo.
 *
 * A reply to a message that has no reply port wakes nobody and only marks
 * the message, so it is made first. The owner learns from the other reply
 * that the structure is its own again, and may queue or free it at once:
 * nothing of the structure is touched here after that reply is on its port.
 * An owner that set both reply ports has to collect both replies before it
 * frees the structure; the first one alone does not tell that we are done.
 * An owner that set none is told nothing, and has to wait for a later
 * vertical blank before it frees the structure.
 */
void internal_ReplyDBufInfo(struct DBufInfo *db, struct GfxBase *GfxBase)
{
    struct Message *first = &db->dbi_SafeMessage;
    struct Message *last = &db->dbi_DispMessage;

    if (first->mn_ReplyPort && !last->mn_ReplyPort)
    {
        first = &db->dbi_DispMessage;
        last = &db->dbi_SafeMessage;
    }

    ReplyMsg(first);
    ReplyMsg(last);
}

#if defined(__AROSEXEC_SMP__)
/*
 * A task can be removed by another while it sleeps in WaitTOF(). Its wait
 * record would stay on TOF_WaitQ, and the VBlank server would signal a task
 * that is gone. task.resource calls this hook, in the context of the caller
 * of RemTask(), before exec removes the task: the record is taken off the
 * queue here. If the server has taken it already, the hook returns only
 * once the server has signalled, so that the task is still there for that
 * signal. See WaitTOF() for what this does not cover.
 */
AROS_UFH3S(void, TOF_TaskRemoved,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(struct Task *, task, A2),
    AROS_UFHA(struct TaskNotifyMsg *, msg, A1))
{
    AROS_USERFUNC_INIT

    struct GfxBase *GfxBase = hook->h_Data;
    struct TOFWait *rec, *next;
    ULONG taken;

    if (msg->tnm_Action != TNA_REMOVED)
        return;

    Disable();
    gfx_LockTOF(GfxBase);

    ForeachNodeSafe(&GfxBase->TOF_WaitQ, rec, next)
    {
        if (rec->tw_Task == task)
            gfx_TakeTOFWait(GfxBase, rec);
    }
    taken = PrivGBase(GfxBase)->tof_taken;

    gfx_UnlockTOF(GfxBase);

    /* No VBlank takes a record of the task from here on */
    gfx_SettleTOF(GfxBase, taken);
    Enable();

    AROS_USERFUNC_EXIT
}
#endif

static int GfxInit(struct GfxBase *LIBBASE)
{
    D(bug("[graphics.library] %s()\n", __func__));

#if defined(__AROSEXEC_SMP__)
    PrivGBase(LIBBASE)->tof_ExecLockBase = OpenResource("execlock.resource");
    if (!PrivGBase(LIBBASE)->tof_ExecLockBase)
        return FALSE;
    PrivGBase(LIBBASE)->tof_lock.lock = SPINLOCK_UNLOCKED;
    PrivGBase(LIBBASE)->tof_lock.s_Owner = NULL;
    NEWLIST(&PrivGBase(LIBBASE)->tof_free);
#endif

    driver_GetMethodBases(LIBBASE);

    D(bug("[graphics.library] %s: obtained method bases\n", __func__));

    NEWLIST(&LIBBASE->BlitWaitQ);
    NEWLIST(&LIBBASE->TextFonts);
    LIBBASE->SimpleSprites = PrivGBase(LIBBASE)->simple_sprites;
    InitSemaphore(&PrivGBase(GfxBase)->hashtab_sema);
    InitSemaphore(&PrivGBase(GfxBase)->view_sema);
    NEWLIST(&PrivGBase(GfxBase)->layersurfaces);
    InitSemaphore(&PrivGBase(GfxBase)->layersurfaces_sema);
    NEWLIST(&PrivGBase(GfxBase)->alphapixtabs);
    InitSemaphore(&PrivGBase(GfxBase)->alphapixtabs_sema);
    InitSemaphore(&PrivGBase(GfxBase)->tfe_hashtab_sema);
    /* Public by name so diskfont.library can arbitrate its TextFonts walks */
    InitSemaphore(&PrivGBase(GfxBase)->fontsem);
    PrivGBase(GfxBase)->fontsem.ss_Link.ln_Name = "graphics.library/TextFonts";
    AddSemaphore(&PrivGBase(GfxBase)->fontsem);

    NEWLIST(&LIBBASE->MonitorList);
    LIBBASE->MonitorList.lh_Type = MONITOR_SPEC_TYPE;
    GfxBase->MonitorListSemaphore = &PrivGBase(GfxBase)->monitors_sema;
    InitSemaphore(GfxBase->MonitorListSemaphore);

    D(bug("[graphics.library] %s: semaphores initialized\n", __func__));

    LIBBASE->hash_table = AllocMem(GFXASSOCIATE_HASHSIZE * sizeof(APTR), MEMF_CLEAR | MEMF_PUBLIC);
    if(!LIBBASE->hash_table)
        return FALSE;

    LIBBASE->HashTableSemaphore = &PrivGBase(GfxBase)->hashtab_sema;
    LIBBASE->ActiViewCprSemaphore = &PrivGBase(GfxBase)->view_sema;

    LIBBASE->NormalDisplayColumns = AROS_NOMINAL_WIDTH;
    LIBBASE->NormalDisplayRows = AROS_NOMINAL_HEIGHT;
    LIBBASE->MaxDisplayColumn = AROS_NOMINAL_WIDTH;
    LIBBASE->MaxDisplayRow = AROS_NOMINAL_HEIGHT;

    PrivGBase(LIBBASE)->basebm = OOP_FindClass(CLID_Hidd_BitMap);
    D(bug("[graphics.library] %s: BitMap class @ 0x%p\n", __func__, PrivGBase(LIBBASE)->basebm));

#if REGIONS_USE_MEMPOOL
    InitSemaphore(&PrivGBase(GfxBase)->regionsem);
    if(!(PrivGBase(GfxBase)->regionpool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR,
                                          sizeof(struct Region) * 20,
                                          sizeof(struct Region) * 20))) {
        return FALSE;
    }

    NEWLIST(&PrivGBase(GfxBase)->ChunkPoolList);
#endif

    D(bug("[graphics.library] %s: Initialise ROMFont...\n", __func__));

    if(!InitROMFont(LIBBASE)) return FALSE;

    D(bug("[graphics.library] %s: Obtaining Gfx HW Root..\n", __func__));

    PrivGBase(GfxBase)->GfxRoot = OOP_NewObject(NULL, CLID_HW_Gfx, NULL);

    D(bug("[graphics.library] %s: Gfx HW Root @ 0x%p\n", __func__, PrivGBase(GfxBase)->GfxRoot));

    if (!PrivGBase(GfxBase)->GfxRoot)
    {
        bug("[graphics.library] %s: failed to create %s root\n", __func__, CLID_HW_Gfx);
        return FALSE;
    }

    D(bug("[graphics.library] %s: Initialise driver...\n", __func__));

    return driver_init(LIBBASE);
}

static int GfxOpen(struct GfxBase *LIBBASE)
{
    struct TextFont *def;

    if(!LIBBASE->DefaultFont) {
        struct TextAttr sysTA;
        sysTA.ta_Name  = (STRPTR)SYSFONTNAME;
        sysTA.ta_YSize = 8;
        sysTA.ta_Style = FS_NORMAL;
        sysTA.ta_Flags = 0;

        def = OpenFont(&sysTA);

        if(!def)
            return 0;

        LIBBASE->DefaultFont = def;
        sysTA.ta_YSize = def->tf_YSize;
    }

    if(! LIBBASE->VBlank) {
#if defined(__AROSEXEC_SMP__)
        APTR TaskResBase = OpenResource("task.resource");
#endif

        NEWLIST(&LIBBASE->TOF_WaitQ);

#if defined(__AROSEXEC_SMP__)
        /* The hook walks TOF_WaitQ, so it is added once the list is set up */
        PrivGBase(LIBBASE)->tof_taskhook.h_Entry = (HOOKFUNC)TOF_TaskRemoved;
        PrivGBase(LIBBASE)->tof_taskhook.h_Data = LIBBASE;
        if (!TaskResBase || !AddTaskNotifyHook(&PrivGBase(LIBBASE)->tof_taskhook))
            bug("[graphics.library] no task.resource: a task removed in WaitTOF() is signalled once more\n");
#endif

        LIBBASE->vbsrv.is_Code         = (VOID_FUNC)TOF_VBlank;
        LIBBASE->vbsrv.is_Data         = LIBBASE;
        LIBBASE->vbsrv.is_Node.ln_Name = "Graphics TOF server";
        LIBBASE->vbsrv.is_Node.ln_Pri  = 10;
        LIBBASE->vbsrv.is_Node.ln_Type = NT_INTERRUPT;

        /* Add a VBLANK server to take care of TOF waiting tasks. */
        AddIntServer(INTB_VERTB, &LIBBASE->vbsrv);
        LIBBASE->VBlank = 50;
    }

    return TRUE;
}

ADD2INITLIB(GfxInit, 0);
ADD2OPENLIB(GfxOpen, 0);

#undef SysBase

/*
 * Tasks signalled, and DBufInfos replied, between two periods under
 * tof_lock: bounds the time the lock is held and what the lists take of
 * the interrupt's stack.
 */
#define TOF_WAKE_BATCH  16
#define TOF_REPLY_BATCH 8

AROS_INTH1(TOF_VBlank, struct GfxBase *, GfxBase)
{
    AROS_INTFUNC_INIT

    struct DBufInfo *ready[TOF_REPLY_BATCH];
    struct DBufInfo **link;
#if defined(__AROSEXEC_SMP__)
    struct Task *wake[TOF_WAKE_BATCH];
    struct TOFWait *rec;
#else
    struct Node *tNode;
#endif
    ULONG count, i;

    /*
     * Counted under the lock: WaitTOF() and internal_QueueDBufInfo() read
     * the counter on another CPU to tell which VBlank they wait for.
     */
    gfx_LockTOF(GfxBase);
    GfxBase->VBCounter++;

    /*
     * The native display interrupt (priority 25) has already installed the
     * queued copper list before this graphics.library server (priority 10)
     * runs.  The bitmap that was replaced is therefore safe to reuse now.
     *
     * The DBufInfos that are due are taken off the list, and their link
     * fields cleared, under the lock. They are replied with the lock
     * released, because a reply wakes a task, and nothing but the two
     * messages is touched then: the owner may queue the structure again
     * while this runs. One that is queued meanwhile is not due before the
     * next VBlank.
     */
    for (;;)
    {
        count = 0;
        link = &PrivGBase(GfxBase)->dbuf_pending;
        while (*link && (count < TOF_REPLY_BATCH))
        {
            struct DBufInfo *db = *link;

            if ((LONG)(GfxBase->VBCounter - db->dbi_Count1) >= 0)
            {
                *link = db->dbi_Link1;
                db->dbi_Link1 = NULL;
                db->dbi_Count1 = 0;
                ready[count++] = db;
            }
            else
                link = (struct DBufInfo **)&db->dbi_Link1;
        }
        gfx_UnlockTOF(GfxBase);

        for (i = 0; i < count; i++)
            internal_ReplyDBufInfo(ready[i], GfxBase);

        if (count < TOF_REPLY_BATCH)
            break;

        gfx_LockTOF(GfxBase);
    }

#if defined(__AROSEXEC_SMP__)
    /*
     * Wake the tasks in WaitTOF().
     *
     * Those that queued before this VBlank are woken: their records are at
     * the head of the queue and carry an older VBCounter. A task that queues
     * while this runs is behind them and waits for the next VBlank, so the
     * server ends however fast tasks come back.
     *
     * Each record is taken off the queue, and its task noted, under the
     * lock; the record belongs to the next task that needs one after that.
     * A task is therefore signalled once for one WaitTOF().
     *
     * Signal() is called with the lock released: it may have to send a call
     * to another CPU, and a CPU that spins for this lock has its interrupts
     * off and does not answer. Between the release and its signal a noted
     * task has no record on the queue, and something else may wake it, or
     * another task remove it. tof_taken is ahead of tof_signalled for that
     * time: a task that was taken does not leave WaitTOF(), and
     * TOF_TaskRemoved() does not return, so that RemTask() does not go on,
     * before the two are level (gfx_SettleTOF()). Every task noted is
     * therefore still there, and still in WaitTOF(), when it is signalled.
     */
    for (;;)
    {
        count = 0;
        gfx_LockTOF(GfxBase);
        while (count < TOF_WAKE_BATCH)
        {
            rec = (struct TOFWait *)GfxBase->TOF_WaitQ.lh_Head;
            if (!rec->tw_Node.mln_Succ || (rec->tw_Frame == GfxBase->VBCounter))
                break;

            wake[count++] = rec->tw_Task;
            gfx_TakeTOFWait(GfxBase, rec);
        }
        PrivGBase(GfxBase)->tof_taken += count;
        gfx_UnlockTOF(GfxBase);

        if (!count)
            break;

        for (i = 0; i < count; i++)
            Signal(wake[i], SIGF_SINGLE);

        __atomic_fetch_add(&PrivGBase(GfxBase)->tof_signalled, count, __ATOMIC_RELEASE);
    }
#else
    if(!IsListEmpty(&GfxBase->TOF_WaitQ)) {
        ForeachNode(&GfxBase->TOF_WaitQ, tNode) {
            Signal((struct Task *)tNode->ln_Name, SIGF_SINGLE);
        }
    }
#endif

    return 0;

    AROS_INTFUNC_EXIT
}

/*
 * Queue a DBufInfo to be replied at the next VBlank.
 *
 * A DBufInfo that is still queued is taken off the list first: an owner
 * without reply ports cannot tell that it is, and a second entry of the
 * same structure would cut off whatever the first one linked to. It is
 * then replied once, at the VBlank of the last call.
 */
void internal_QueueDBufInfo(struct DBufInfo *db, struct GfxBase *GfxBase)
{
    struct DBufInfo **link;

    Disable();
    gfx_LockTOF(GfxBase);
    for (link = &PrivGBase(GfxBase)->dbuf_pending; *link;
         link = (struct DBufInfo **)&(*link)->dbi_Link1)
    {
        if (*link == db)
        {
            *link = db->dbi_Link1;
            break;
        }
    }
    db->dbi_Count1 = GfxBase->VBCounter + 1;
    db->dbi_Link1 = PrivGBase(GfxBase)->dbuf_pending;
    PrivGBase(GfxBase)->dbuf_pending = db;
    gfx_UnlockTOF(GfxBase);
    Enable();
}
