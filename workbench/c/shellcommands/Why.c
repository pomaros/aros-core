/*
    Copyright (C) 1995-2001, The AROS Development Team. All rights reserved.

    Desc: Why CLI command
*/

/******************************************************************************


    NAME

        Why

    SYNOPSIS

    LOCATION

        C:

    FUNCTION

        Print additional information why an operation failed. Ordinarily
        when a command fails a brief message is printed that typically
        includes the name of the command that failed but provides few
        details. Why fills in details related to the failed operation.

        Why prints the return code of the last command, the error it left,
        and what the system refused to it while it ran: memory it could not
        have, a library or a device that would not open, a program file the
        loader turned down. A program that gives up without a message is
        usually explained by the last of these.

    INPUTS

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

    HISTORY

******************************************************************************/


#include <stdio.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/var.h>

#include <aros/shcommands.h>

AROS_SH0(Why, 41.4)
{
    AROS_SHCOMMAND_INIT

    struct CommandLineInterface *cli;
    LONG  lasterror;
    int   error = RETURN_OK;
    TEXT  refused[1100];

    if ((cli = Cli()) != NULL)
    {
        LONG code = cli->cli_ReturnCode;
        LONG length = GetVar("Refused", refused, sizeof(refused), GVF_LOCAL_ONLY | LV_VAR);

        lasterror = cli->cli_Result2;

        if (code == 0 || (lasterror == 0 && length <= 0))
        {
            if (code != 0)
                Printf("The last command failed with return code %ld and left no reason\n", code);
            else
                VPrintf("The last command did not set a return-value\n", NULL);
        }
        else
        {
            if (lasterror != 0)
                PrintFault(lasterror, "The last command failed, reason");
            else
                Printf("The last command failed with return code %ld\n", code);
            if (length > 0)
            {
                /* The Shell keeps what the system refused to the command. */
                PutStr("While it ran: ");
                PutStr(refused);
                PutStr("\n");
            }
        }
        SetIoErr(0);
    }
    else
    {
        error = RETURN_FAIL;
    }

    return error;

    AROS_SHCOMMAND_EXIT
}
