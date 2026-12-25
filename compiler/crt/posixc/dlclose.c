/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function dlclose().
*/

#include <exec/lists.h>
#include <proto/exec.h>

#include "__dl.h"

/*****************************************************************************

    NAME */
#include <dlfcn.h>

        int dlclose(

/*  SYNOPSIS */
        void *handle)

/*  FUNCTION
        Releases a reference that dlopen() returned. The last one runs the
        module's destructors, closes the libraries it opened and unloads it,
        unless it was opened with RTLD_NODELETE.

    INPUTS
        handle - a handle from dlopen()

    RESULT
        0, or -1 with the reason in dlerror().

    NOTES
        The handle of dlopen(NULL) can be closed any number of times.

    EXAMPLE

    BUGS

    SEE ALSO
        dlopen(), dlsym(), dlerror()

    INTERNALS

******************************************************************************/
{
    struct __dl_space *space = __dl_space();
    struct __dl_module *module;

    if (handle == __DL_SELF)
        return 0;

    if (space == NULL)
        return -1;
    ObtainSemaphore(&space->sem);
    module = __dl_find(space, handle);
    if (module == NULL)
    {
        ReleaseSemaphore(&space->sem);
        __dl_seterror(NULL, "invalid handle");
        return -1;
    }
    if (--module->refs == 0 && !module->nodelete)
    {
        REMOVE((struct Node *)module);
        __dl_unload(module);
    }
    ReleaseSemaphore(&space->sem);
    return 0;
}
