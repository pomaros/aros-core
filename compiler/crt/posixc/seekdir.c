/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include "__dirdesc.h"

/*****************************************************************************

    NAME */

#include <dirent.h>

        void seekdir(

/*  SYNOPSIS */
        DIR *dir,
        off_t offset)

/*  FUNCTION

    INPUTS
        dir    - the directory stream
        offset - a value telldir() returned for this stream

    RESULT

    NOTES
        The next readdir() returns the entry that followed when telldir()
        gave offset, as long as the directory has not changed. A position
        inside the batch the stream holds costs no packet, a later one is
        reached by reading on, an earlier one by reading again from the
        first entry.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    __posixc_dir_seek(dir, offset);
}
