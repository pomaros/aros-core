/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Desc: Load the default Workbench
*/
/******************************************************************************

    NAME

        LoadWB

    SYNOPSIS

        -DEBUG=DEBUG/S, DELAY/S, CLEANUP/S, NEWPATH/S

    LOCATION

        C:

    FUNCTION

        Starts the Workbench program of the ROM, if there is one and it does
        not run yet.

        Programs started from the desktop have no Shell; they look for
        commands in the path of the Workbench. NEWPATH makes the path of the
        current Shell (see Path) that path.

    INPUTS

        NEWPATH  --  give the Workbench the path of the current Shell
        DEBUG, DELAY, CLEANUP  --  accepted for AmigaOS scripts, no effect

    EXAMPLE

        Path Work:Tools ADD
        LoadWB NEWPATH

******************************************************************************/

#include <exec/types.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <workbench/workbench.h>
#include <proto/workbench.h>

#include <aros/shcommands.h>

const TEXT version[] = "$VER: LoadWB 42.4 (22.12.2026)";

AROS_SH4H(LoadWB, 42.4, "Load the default Workbench",
AROS_SHAH(BOOL, -DEBUG=, DEBUG  , /S, FALSE, "No effect"),
AROS_SHAH(BOOL, , DELAY  , /S, FALSE, "No effect"),
AROS_SHAH(BOOL, , CLEANUP, /S, FALSE, "No effect"),
AROS_SHAH(BOOL, , NEWPATH, /S, FALSE, "Give the Workbench the path of this Shell"))
{
    AROS_SHCOMMAND_INIT

    struct CommandLineInterface *cli = Cli();
    struct Library *WorkbenchBase = OpenLibrary("workbench.library", 0);

    if (!WorkbenchBase)
        return RETURN_FAIL;

    StartWorkbench(0, SHArg(NEWPATH) && cli ? (APTR)cli->cli_CommandDir : NULL);
    CloseLibrary(WorkbenchBase);

    return RETURN_OK;

    AROS_SHCOMMAND_EXIT
}
