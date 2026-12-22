/*
    Copyright (C) 1995-2013, The AROS Development Team. All rights reserved.
    Copyright (C) 2001-2003, The MorphOS Development Team. All Rights Reserved.
*/

#include "intuition_intern.h"
#include <proto/exec.h>

#if defined(__AROSEXEC_SMP__)
#include <proto/kernel.h>
#define KernelBase GetPrivIBase(IntuitionBase)->PortOwnerKernelBase
#endif

/* The windows whose port signals a task are on one list, so that the end of a
 * task that no window signals, which is nearly every task, goes by without
 * IntuitionBase's lock (TaskExitWindows()). The list is held for a few
 * instructions: nothing may wait or take another lock meanwhile. */
static void LockOwners(struct IntuitionBase *IntuitionBase)
{
    Disable();
#if defined(__AROSEXEC_SMP__)
    if (KernelBase)
        KrnSpinLock(&GetPrivIBase(IntuitionBase)->PortOwnerLock, NULL, SPINLOCK_MODE_WRITE);
#endif
}

static void UnlockOwners(struct IntuitionBase *IntuitionBase)
{
#if defined(__AROSEXEC_SMP__)
    if (KernelBase)
        KrnSpinUnLock(&GetPrivIBase(IntuitionBase)->PortOwnerLock);
#endif
    Enable();
}

static void ChangeOwner(struct IntWindow *window, struct Task *task, struct IntuitionBase *IntuitionBase)
{
    struct IntWindow **link = &GetPrivIBase(IntuitionBase)->OwnedWindows;

    if (window->portowner && !task)
    {
        while (*link != window)
            link = &(*link)->nextowned;
        *link = window->nextowned;
        window->nextowned = NULL;
    }
    else if (!window->portowner && task)
    {
        window->nextowned = *link;
        *link = window;
    }
    window->portowner = task;
}

/* Every change of a window's portowner. */
void SetPortOwner(struct Window *window, struct Task *task, struct IntuitionBase *IntuitionBase)
{
    LockOwners(IntuitionBase);
    ChangeOwner(IW(window), task, IntuitionBase);
    UnlockOwners(IntuitionBase);
}

BOOL OwnsWindow(struct Task *task, struct IntuitionBase *IntuitionBase)
{
    struct IntWindow *window;

    LockOwners(IntuitionBase);
    window = GetPrivIBase(IntuitionBase)->OwnedWindows;
    while (window && window->portowner != task)
        window = window->nextowned;
    UnlockOwners(IntuitionBase);
    return window != NULL;
}

/* Take the port from a window that still signals this task. A window another
 * task has taken over meanwhile keeps its port. */
BOOL OrphanWindow(struct Window *window, struct Task *task, struct IntuitionBase *IntuitionBase)
{
    BOOL owned;

    LockOwners(IntuitionBase);
    owned = IW(window)->portowner == task;
    if (owned)
    {
        window->UserPort = NULL;
        ChangeOwner(IW(window), NULL, IntuitionBase);
        IW(window)->specialflags |= SPFLAG_ORPHAN;
    }
    UnlockOwners(IntuitionBase);
    return owned;
}

/* Called where the program's port is known to be valid, so that the end of
 * its task can be handled without reading the port. */
static void RecordPortOwner(struct Window *window, struct IntuitionBase *IntuitionBase)
{
    struct MsgPort *port = window->UserPort;

    SetPortOwner(window, port && (port->mp_Flags & PF_ACTION) == PA_SIGNAL ?
        (struct Task *)port->mp_SigTask : NULL, IntuitionBase);
}

/*****************************************************************************

    NAME */
#include <intuition/intuition.h>
#include <proto/intuition.h>

        AROS_LH2(BOOL, ModifyIDCMP,

/*  SYNOPSIS */
        AROS_LHA(struct Window *, window, A0),
        AROS_LHA(ULONG          , flags, D0),

/*  LOCATION */
        struct IntuitionBase *, IntuitionBase, 25, Intuition)

/*  FUNCTION
        This routine modifies the state of your window's IDCMP (Intuition
        Direct Communication Message Port).

        Depending on the current state in the IDCMPFlags of the window and
        the specified flags these actions are possible:

        IDCMP   flags   Action
        0       0       Nothing happens.
        0       !=0     The flags are copied in the IDCMPFlags of the window
                        and a MessagePort is created and stored in the
                        UserPort of the window.
        !=0     0       The IDCMPFlags are cleared and the MessagePort in the
                        UserPort is deleted.
        !=0     !=0     The flags are copied to the IDCMPFlags of the
                        window.

    INPUTS
        window - The window to change the IDCMPFlags in.
        flags - New flags for the IDCMPFlags of the window. See
            intuition/intuition.h for the available flags.

    RESULT
        TRUE if the change could be made and FALSE otherwise.

    NOTES
        You can set up the Window->UserPort to any port of your own
        before you call ModifyIDCMP().  If IDCMPFlags is non-null but
        your UserPort is already initialized, Intuition will assume that
        it's a valid port with task and signal data preset and Intuition
        won't disturb your set-up at all, Intuition will just allocate
        the Intuition message port half of it.  The converse is true
        as well:  if UserPort is NULL when you call here with
        IDCMPFlags == NULL, Intuition will deallocate only the Intuition
        side of the port.

        This allows you to use a port that you already have allocated:
 
        - OpenWindow() with IDCMPFlags equal to NULL (open no ports)
        - set the UserPort variable of your window to any valid port of your
          own choosing
        - call ModifyIDCMP with IDCMPFlags set to what you want
        - then, to clean up later, set UserPort equal to NULL before calling
          CloseWindow() (leave IDCMPFlags alone)  BUT FIRST: you must make
          sure that no messages sent your window are queued at the port,
          since they will be returned to the memory free pool.

        For an example of how to close a window with a shared IDCMP,
        see the description for CloseWindow().

        Intuition v50 features a WA_UserPort tag, which allows to set
        the UserPort at OpenWindow stage. Please note that using this tag
        changes the behaviour of ModifyIDCMP() slightly. Creating/disposing
        message ports is now up to the app. ModifyIDCMP(win,0) still clears
        win->UserPort pointer, but the message port is NOT disposed - you
        need to store it and dispose yourself! Also calling
        ModifyIDCMP(win,someidcmp) on a window with NULL win->UserPort will
        NOT create a new port!

    EXAMPLE

    BUGS

    SEE ALSO
        OpenWindow(), CloseWindow(), intuition/extensions.h

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    DEBUG_MODIFYIDCMP(dprintf("ModifyIDCMP: Window 0x%lx IDCMP 0x%lx Old 0x%lx\n",
                              window, flags, window->IDCMPFlags));

    SANITY_CHECKR(window,FALSE)

#ifdef SKINS
    if (((struct IntWindow *)window)->specialflags & SPFLAG_USERPORT)
    {
        window->IDCMPFlags = flags;
        RecordPortOwner(window, IntuitionBase);
        if (!flags)
        {
            Forbid();
            window->UserPort = NULL;
            RecordPortOwner(window, IntuitionBase);
            Permit();
        }
        return TRUE;
    }
#endif

    Forbid();

    if (!window->IDCMPFlags && flags && !window->UserPort)
    {
        window->UserPort = CreateMsgPort ();

        if (!window->UserPort)
        {
            Permit();
            return FALSE;
        }
    }

    window->IDCMPFlags = flags;

    if (!flags)
    {
        if (window->UserPort)
        {
            DeleteMsgPort (window->UserPort);
            window->UserPort = NULL;
        }
    }
    RecordPortOwner(window, IntuitionBase);

    Permit();

    return TRUE;

    AROS_LIBFUNC_EXIT
} /* ModifyIDCMP */
