/*
    Copyright (C) 1995-2025, The AROS Development Team. All rights reserved.

    C99 function fclose().
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <stdlib.h>
#include <unistd.h>
#include "__stdio.h"
#include "__fdesc.h"

#include "__posixc_intbase.h"

/*****************************************************************************

    NAME */
#include <stdio.h>

        int fclose (

/*  SYNOPSIS */
        FILE * stream)

/*  FUNCTION
        Closes a stream.

    INPUTS
        stream - Stream to close.

    RESULT
        Upon successful completion 0 is returned. Otherwise, EOF is
        returned and the global variable errno is set to indicate the
        error. In either case no further access to the stream is possible.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        fopen(), open(), close()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    FILENODE * fn;

    if (close(stream->fd) == -1)
        return EOF;

    fn = FILE2FILENODE (stream);
    /* Of an ended base: part of it (__stdio_orphan()) */
    if (!fn->Node.mln_Succ)
        return 0;

    /* internalpool is shared with the fd machinery and exec pools are
       not thread-safe; the stdio_files list is equally unguarded. */
    __fdesc_lock();
    Remove ((struct Node *)fn);
    FreePooled(PosixCBase->internalpool, fn, sizeof(FILENODE));
    __fdesc_unlock();

    return 0;
} /* fclose */

