/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
*/

#include <proto/dos.h>

#include <errno.h>

#include "__posixc_intbase.h"
#include "__stat.h"
#include "__upath.h"
#include "__cwd_runtime.h"

/*****************************************************************************

    NAME */

#include <sys/stat.h>

        int lstat(

/*  SYNOPSIS */
        const char  *path,
        struct stat *sb)

/*  FUNCTION
        Returns information about a file like stat does except that lstat
        does not follow symbolic links. Information is stored in stat
        structure. Consult stat() documentation for detailed description
        of that structure.

    INPUTS
        path - Pathname of the file
        sb - Pointer to stat structure that will be filled by the lstat() call.

    RESULT
        0 on success and -1 on error. If an error occurred, the global
        variable errno is set.

    NOTES
        Only the final component of path is exempt from soft link
        resolution. A path that names a root or ends in a separator has
        no such component and is resolved like stat().

    EXAMPLE

    BUGS

    SEE ALSO
        stat(), fstat(), readlink()

    INTERNALS
        The handler's locate packet preserves the final link. For a link
        or an exclusively locked entry, examine its parent directory.
        Consult stat() documentation for details.

******************************************************************************/
{
    POSIXC_CWD_SCOPE_OR_RETURN(-1);
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    /* check for empty path before potential conversion from "." to "" */
    if (PosixCBase->doupath && path && *path == '\0')
    {
        errno = ENOENT;
        return -1;
    }

    path = __path_u2a(path);
    if (path == NULL)
        return -1;

    return __posixc_lstat_path(path, sb, FALSE);
}
