/*
    Copyright (C) 1995-2023, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function execvp().
*/

#include <aros/debug.h>

#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>

#include "__exec.h"
#include "__posixc_env.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        int execvp(

/*  SYNOPSIS */
        const char *file,
        char *const argv[])
        
/*  FUNCTION
        Executes a file with given name. A name without '/' or ':' is
        searched for: in the directories of PATH if it is set, then in the
        program's Shell command path (C:Path), then in C:. PATH holds Unix
        paths separated by ':' when Unix path conversion is on, AROS paths
        separated by ';' otherwise (SYS:Tools;Work:bin). Empty and relative
        entries are relative to the current directory. Directories and
        files without the E protection bit are skipped.

    INPUTS
        file - Name of the file to execute.
        argv - Array of arguments given to main() function of the executed
        file.

    RESULT
        Returns -1 and sets errno appropriately in case of error, otherwise
        doesn't return.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        execve(), execl(), execlp(), execv()
        
    INTERNALS

******************************************************************************/
{
    char ***environptr = __posixc_get_environptr();
    char **environ = (environptr != NULL) ? *environptr : NULL;
    APTR id = __exec_prepare(file, 1, argv, environ);
    if(!id)
        return -1;
    
    __exec_do(id);
    
    assert(0); /* not reached */
    return -1;
} /* execvp() */

