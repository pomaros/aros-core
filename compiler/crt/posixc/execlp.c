/*
    Copyright (C) 2008-2023, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    POSIX.1-2008 function execlp().
*/

#include <aros/debug.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>

#include "__exec.h"
#include "__posixc_env.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        int execlp(

/*  SYNOPSIS */
        const char *file,
        const char *arg, ...)
        
/*  FUNCTION
        Executes a file with given name, like execve() with the calling
        program's environment.

        A name that contains '/' or ':' is used as it is. Any other name
        is searched for, in this order:
          1. the entries of PATH, when PATH is set. PATH is read in
             either form, whatever the caller's path convention, as the
             variable is inherited between programs of both kinds: AROS
             paths separated by ';', for example "SYS:Tools;Work:bin", or
             Unix paths separated by ':', a volume written as /SYS/C, the
             form __posixc_nixmain() gives it. A value without ';' whose
             entries all start with '/' or '.' is in Unix form; any other
             value is in AROS form. An empty entry is the current
             directory; relative entries are relative to the caller's
             current directory.
          2. the program's Shell command path (C:Path): the calling
             Process's, or for a thread without a Shell of its own the one
             of the Process that started the program.
          3. C:
        The current directory is searched only when PATH names it.
        Directories and files whose E protection bit is cleared are
        skipped. The first match is run under its full name.

    INPUTS
        file - Name of the file to execute.
        arg - First argument passed to the executed file.
        ... - Other arguments passed to the executed file.

    RESULT
        Returns -1 and sets errno in case of error, otherwise does not
        return. The search fails with ENOENT when nothing matched, EACCES
        when only files without the E bit matched.

    NOTES
        Commands that exist only in the resident list (C:Resident) are not
        found: the search looks for files. No boot script of AROS or
        PomAROS makes a command resident, and the segments dos.library and
        the Shell register (file systems, "shell", "CLI") are not commands.

        The one exception is the name Shell, when no file has it: it runs
        the AmigaDOS user shell (the one NewShell opens) in the new
        process, which keeps its process id until the shell ends. Without
        arguments and on a terminal (interactive standard input, output and
        error) the shell reads commands until EndCLI or end of file.
        "Shell -c line" runs the command line, other arguments are run as
        one command line, and the shell then ends with the command's return
        code; without arguments and off a terminal it runs the commands on
        standard input.

    EXAMPLE

    BUGS

    SEE ALSO
        execve(), execl(), execv(), execvp()
        
    INTERNALS

******************************************************************************/
{
    va_list args;
    char *const *argv;
    char ***environptr = __posixc_get_environptr();
    char **environ = (environptr != NULL) ? *environptr : NULL;

    va_start(args, arg);
    
    if(!(argv = __exec_valist2array(arg, args)))
    {
        va_end(args);
        errno = ENOMEM;
        return -1;
    }

    va_end(args);

    APTR id = __exec_prepare(file, 1, argv, environ);
    __exec_cleanup_array();
    if (!id)
        return -1;

    __exec_do(id);
    
    assert(0); /* Should not be reached */
    return -1;
} /* execlp() */

