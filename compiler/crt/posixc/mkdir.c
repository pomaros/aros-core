/*
    Copyright (C) 1995-2012, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function mkdir().
*/

#include <string.h>
#include <proto/dos.h>
#include <errno.h>
#include <stdlib.h>
#include "__upath.h"

/*****************************************************************************

    NAME */
#include <sys/stat.h>

        int mkdir (

/*  SYNOPSIS */
        const char *path,
        mode_t      mode)

/*  FUNCTION
         Make a directory file

    INPUTS
        path - the path of the directory being created
        mode - the permission flags for the directory

    RESULT
        0 on success or -1 on errorr.

    NOTES


    EXAMPLE

    BUGS

    SEE ALSO
        chmod(),  __posixc_stat(),  umask()

    INTERNALS

******************************************************************************/

{
    BPTR lock;
    char *apath;

    if (!path) /*safety check */
    {
        errno = EFAULT;
        return -1;
    }

    apath = (char*) __path_u2a(path);
    if (!apath)
        return -1;
        
    /* Duplicate apath to avoid modifying function argument if !__upath */
    apath = strdup(apath);
    if (!apath)
    {
        errno = ENOMEM;
        return -1;
    }

    /* Remove possible trailing / to avoid problems in handlers */
    if(strlen(apath) > 0 && apath[strlen(apath)-1] == '/')
        apath[strlen(apath)-1] = '\0';
    
    lock = CreateDir((STRPTR) apath);
    if (!lock)
    {
        LONG error = IoErr();

        /* Handlers refuse the name of an existing object in their own ways,
           a volume's root above all ("DATA:" has no name to create). */
        if (error != ERROR_OBJECT_EXISTS && (lock = Lock(apath, SHARED_LOCK)))
        {
            UnLock(lock);
            error = ERROR_OBJECT_EXISTS;
        }
        free(apath);
        errno = __stdc_ioerr2errno(error);
        return -1;
    }
    free(apath);

    UnLock(lock);

    return 0;
}

