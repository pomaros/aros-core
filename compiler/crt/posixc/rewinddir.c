/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include "__dirdesc.h"

/*****************************************************************************

    NAME */

#include <dirent.h>

        void rewinddir(

/*  SYNOPSIS */
        DIR *dir)

/*  FUNCTION

    INPUTS
        dir - the directory stream

    RESULT

    NOTES
        The next readdir() returns the first entry of the directory as it
        is now, as after opendir().

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    __posixc_dir_rewind(dir);
}
