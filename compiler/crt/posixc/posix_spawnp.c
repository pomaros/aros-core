/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function posix_spawnp().
*/

#include "__spawn.h"

/*****************************************************************************

    NAME */
#include <spawn.h>

        int posix_spawnp(

/*  SYNOPSIS */
        pid_t *__restrict pid,
        const char *__restrict file,
        const posix_spawn_file_actions_t *file_actions,
        const posix_spawnattr_t *__restrict attrp,
        char *const argv[__restrict],
        char *const envp[__restrict])

/*  FUNCTION
        As posix_spawn(), but file is searched for as execvp() does, in
        the caller before any file action is applied: a relative PATH entry
        means the caller's directory, not the one given to the child.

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
        The PATH used is the caller's, not the one in envp.

    INPUTS
        pid - where the child's process id is stored, or NULL
        file - the program, searched for when it has no '/' or ':'
        file_actions - descriptor and directory changes for the child, or NULL
        attrp - spawn attributes, or NULL
        argv - the arguments, argv[0] being the program name, NULL terminated
        envp - the environment, NULL terminated; NULL keeps the caller's

    RESULT
        0 on success, else an error number (errno is not changed): EINVAL,
        ENOENT, EACCES, ENOEXEC, ENOMEM, EBADF and others from the file actions,
        ENOTSUP for an attribute flag that cannot be honoured, EAGAIN when no
        process can be created, ENOSYS when the caller is not a DOS Process.
        The search gives ENOENT when nothing matched, EACCES when only files
        without the E bit matched.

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
        posix_spawn(), execvp()

    INTERNALS

******************************************************************************/
{
    return __posix_spawn(pid, file, 1, file_actions, attrp, argv, envp);
} /* posix_spawnp() */
