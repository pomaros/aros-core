/*
    Copyright (C) 1995-2020, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Start the Workbench and give it its search path.
*/

#include <exec/types.h>
#include <exec/ports.h>
#include <utility/tagitem.h>
#include <dos/dos.h>
#include <workbench/workbench.h>

#include "workbench_intern.h"
#include "support.h"

#include <aros/debug.h>

/*****************************************************************************

    NAME */
    #include <proto/workbench.h>

    AROS_LH2(BOOL, StartWorkbench,
/*  SYNOPSIS */
    AROS_LHA(ULONG,           flags,  D0),
    AROS_LHA(APTR,            ptr,    D1),

/*  LOCATION */
    struct WorkbenchBase *, WorkbenchBase, 7, Workbench)

/*  FUNCTION
        Starts the Workbench program of the ROM, if there is one and it does
        not run yet, and sets the command search path of the Workbench: the
        one programs started from the desktop, which have no Shell, get from
        WorkbenchControl(WBCTRLA_DuplicateSearchPath).

    INPUTS
        flags - none defined; pass 0.
        ptr   - the new search path, a BPTR to a list as in cli_CommandDir, or
                NULL to keep the present one. The list is copied.

    RESULT
        TRUE if the Workbench program was started.

    NOTES
        Without this call the path is that of the Shell whose program opened
        workbench.library first, and empty if that program had no Shell.
        C:LoadWB NEWPATH passes the path of its own Shell.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT
    IPTR rc = FALSE;

    if (ptr != NULL)
    {
        BPTR path = DuplicateSearchPath((BPTR)ptr), old;

        if (path != BNULL)
        {
            LockWorkbench();
            old = WorkbenchBase->wb_SearchPath;
            WorkbenchBase->wb_SearchPath = path;
            UnlockWorkbench();
            FreeSearchPath(old);
        }
    }

    /* Start Workbook, if we have it. */
    D(bug("StartWorkbench: ptr = %p\n", ptr));
    Forbid();
    if (!WorkbenchBase->wb_WBStarted) {
        struct Segment *seg;
        BPTR wbseg = 0;

        seg = FindSegment("Workbook", NULL, TRUE);
        if (seg != NULL)
            wbseg = seg->seg_Seg;
        D(bug("StartWorkbench: DOSBase = %p, Segment = %p\n", DOSBase, BADDR(wbseg)));
        if (wbseg) {
            struct TagItem tags[] =
            {
                /* FIXME: check tags */
                { NP_Entry, (IPTR)BADDR(wbseg) },
                { NP_WindowPtr, (IPTR)-1 },
                { NP_ConsoleTask, (IPTR)BNULL },
                { NP_CurrentDir, (IPTR)BNULL },
                { NP_Name, (IPTR)"Workbench" },
                { NP_Cli, TRUE },
                { NP_Priority, 1 },
                { TAG_END , 0 }
            };
            if (CreateNewProc((struct TagItem *)tags)) {
                rc = TRUE;
                WorkbenchBase->wb_WBStarted = TRUE;
            }
        }
    }
    Permit();
    return rc;
        
    AROS_LIBFUNC_EXIT
} /* StartWorkbench() */
