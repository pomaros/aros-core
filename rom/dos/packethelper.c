/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <aros/debug.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <string.h>

#include "dos_intern.h"

BOOL getpacketinfo(struct DosLibrary *DOSBase, CONST_STRPTR name, struct PacketHelperStruct *phs)
{
    CONST_STRPTR colon = strchr(name, ':');
    BSTR bstrname;

    phs->name = BNULL;
    phs->port = NULL;
    phs->lock = BNULL;
    phs->dp = NULL;
    if (colon == NULL)
    {
        struct Process *me = (struct Process *)FindTask(NULL);
        BPTR cur;
        struct FileLock *fl;

        ASSERT_VALID_PROCESS(me);
        bstrname = C2BSTR(name);
        if (!bstrname) {
            SetIoErr(ERROR_NO_FREE_STORE);
            return FALSE;
        }
        cur = me->pr_CurrentDir;
        if (cur && cur != (BPTR)-1) {
            fl = BADDR(cur);
            phs->port = fl->fl_Task;
            phs->lock = cur;
        } else {
            phs->port = DOSBase->dl_Root->rn_BootProc;
            phs->lock = BNULL;
        }
        phs->name = bstrname;
        return TRUE;
    } else { /* ":" */
        /* The handler gets the part after the device name, relative to
           dvp_Lock, as Lock() and Open() pass it. With the whole name, a
           handler that resolves "XXX:" from the volume root (fat-handler)
           looked for "C:Foo" as ":Foo", so these calls failed through an
           assign of a subdirectory. */
        struct DevProc *dvp = GetDeviceProc(name, NULL);
        if (dvp == NULL)
            return FALSE;
        bstrname = C2BSTR(colon + 1);
        if (!bstrname) {
            FreeDeviceProc(dvp);
            SetIoErr(ERROR_NO_FREE_STORE);
            return FALSE;
        }
        phs->name = bstrname;
        phs->port = dvp->dvp_Port;
        phs->lock = dvp->dvp_Lock;
        phs->dp = dvp;
        return TRUE;
    }
}

BOOL getdevpacketinfo(struct DosLibrary *DOSBase, CONST_STRPTR devname, CONST_STRPTR name, struct PacketHelperStruct *phs)
{
    if ((phs->dp = GetDeviceProc(devname, NULL)) == NULL)
        return DOSFALSE;
    /* we're only interested in real devices */
    if (phs->dp->dvp_DevNode == NULL ||
        phs->dp->dvp_DevNode->dol_Type != DLT_DEVICE) {
        FreeDeviceProc(phs->dp);
        SetIoErr(ERROR_DEVICE_NOT_MOUNTED);
        return DOSFALSE;
    }
    phs->port = phs->dp->dvp_Port;
    phs->lock = BNULL;
    phs->name = BNULL;
    if (!name)
        return TRUE;
    phs->name = C2BSTR(name);
    if (!phs->name) {
        FreeDeviceProc(phs->dp);
        SetIoErr(ERROR_NO_FREE_STORE);
        return DOSFALSE;
    }
    return TRUE;
}

void freepacketinfo(struct DosLibrary *DOSBase, struct PacketHelperStruct *phs)
{
    LONG error = IoErr();
    /* A nonbinding assign owns a lock: FreeDeviceProc can call UnLock.
     * Cleanup must preserve the handler's packet error for its caller. */
    if (phs->dp)
        FreeDeviceProc(phs->dp);
    FREEC2BSTR(phs->name);
    SetIoErr(error);
}

/* Send 'action' for the object 'name' to its handler: the packet arguments
 * are (lock, name, a, b), or (0, lock, name, a) if 'lead' is set. Returns the
 * packet's result, or DOSFALSE if 'name' could not be resolved. */
SIPTR pathpacket(struct DosLibrary *DOSBase, CONST_STRPTR name, LONG action, BOOL lead, SIPTR a, SIPTR b)
{
    struct PacketHelperStruct phs;
    SIPTR status = DOSFALSE;

    if (getpacketinfo(DOSBase, name, &phs)) {
        if (lead)
            status = dopacket4(DOSBase, NULL, phs.port, action, BNULL, phs.lock, phs.name, a);
        else
            status = dopacket4(DOSBase, NULL, phs.port, action, phs.lock, phs.name, a, b);
        freepacketinfo(DOSBase, &phs);
    }
    return status;
}
