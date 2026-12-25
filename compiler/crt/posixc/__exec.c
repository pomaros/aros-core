/*
    Copyright (C) 2008-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Support functions for POSIX exec*() functions.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <dos/elf.h>
#include <workbench/workbench.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/workbench.h>

#include <aros/libcall.h>

#include <errno.h>
#include <ctype.h>
#include <assert.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>

#include "__posixc_intbase.h"
#include "__exec.h"
#include "__posixc_env.h"
#include "__upath.h"
#include "__fdesc.h"
#include "__cwd_runtime.h"
#include "__vfork.h"
#include "__spawn.h"
#include "__fd_namespace.h"

static BOOL containswhite(const char *str);
static char *escape(const char *str);
static char *appendarg(char *argptr, int *argptrsize, const char *arg, APTR pool);
static char *appendargs(char *argptr, int *argptrsize, char *const args[], APTR pool);
static void __exec_cleanup(struct PosixCIntBase *PosixCBase);

static void __exec_do_regular(struct PosixCIntBase *PosixCBase);
static void __exec_do_pretend_child(struct PosixCIntBase *PosixCBase);
static char * assign_filename(const char *filename, int searchpath, struct PosixCIntBase *PosixCBase);
static APTR __exec_prepare_pretend_child(char *filename2, char *const argv[], char *const envp[],
        struct PosixCIntBase *PosixCBase);
static APTR __exec_prepare_regular(char * filename2, char *const argv[], char *const envp[],
        char **environ, BOOL later, struct PosixCIntBase *PosixCBase);
static APTR prepare(const char *filename, int searchpath, char *const argv[],
        char *const envp[], BOOL later);

/* Public functions */
/********************/

void __exec_do(APTR id)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    D(bug("[__exec_do] Entering, id(%x)\n", id));

    /* id is unused */
    (void)id;

    if (PosixCBase->flags & PRETEND_CHILD)
    {
        /* forking parent executing child code prior to child taking over */
        __exec_do_pretend_child(PosixCBase);
    }
    else
    {
        /* exec* without fork or forked child executing exec* */
        __exec_do_regular(PosixCBase);
    }
}

APTR __exec_prepare(const char *filename, int searchpath, char *const argv[], char *const envp[])
{
    return prepare(filename, searchpath, argv, envp, FALSE);
}

APTR __exec_prepare_later(const char *filename, int searchpath, char *const argv[], char *const envp[])
{
    return prepare(filename, searchpath, argv, envp, TRUE);
}

/* Loads filename_dos into exec_seglist: 0 or an error number. */
static int load_program(struct PosixCIntBase *PosixCBase, const char *filename_dos)
{
    SIPTR load_args[] = { (SIPTR)filename_dos }, load_error = 0;

    PosixCBase->exec_seglist = (BPTR)__cwd_runtime_native(
        POSIXC_CONTEXT_LOAD_SEG, load_args, &load_error);
    if (PosixCBase->exec_seglist)
        return 0;
    return load_error ? __stdc_ioerr2errno((LONG)load_error) : ENOEXEC;
}

int __exec_load(APTR id)
{
    struct PosixCIntBase *PosixCBase = __cwd_runtime_base();
    int error;

    (void)id;
    if (!PosixCBase->exec_program)
        return 0; /* loaded by the preparation, or the user shell */

    if (__cwd_runtime_scope_enter())
    {
        struct __cwd_scope_guard scope __attribute__((cleanup(__cwd_scope_end))) = { TRUE };

        error = load_program(PosixCBase, PosixCBase->exec_taskname);
    }
    else
        error = ENOMEM;
    Close(PosixCBase->exec_program);
    PosixCBase->exec_program = BNULL;
    if (error)
        __exec_cleanup(PosixCBase);
    return error;
}

/* Opens the program when its header is that of an ELF object LoadSeg()
   accepts, and BNULL for anything else: LoadSeg() then says at once what is
   wrong with it. The open file keeps the program from being deleted or
   replaced until it is loaded. */
static BPTR open_loadable(const char *filename_dos)
{
    struct elfheader eh;
    BPTR file = Open((CONST_STRPTR)filename_dos, MODE_OLDFILE);

    if (!file)
        return BNULL;
    if (Read(file, &eh, sizeof(eh)) == sizeof(eh) &&
        eh.ident[0] == 0x7f && eh.ident[1] == 'E' &&
        eh.ident[2] == 'L' && eh.ident[3] == 'F' &&
        eh.ident[EI_CLASS] == AROS_ELF_CLASS &&
        eh.ident[EI_DATA] == AROS_ELF_DATA &&
        eh.ident[EI_VERSION] == EV_CURRENT &&
        eh.type == ET_REL && eh.machine == AROS_ELF_MACHINE)
        return file;
    Close(file);
    return BNULL;
}

static APTR prepare(const char *filename, int searchpath, char *const argv[],
        char *const envp[], BOOL later)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    char *filename2 = NULL;
    char ***environptr = __posixc_get_environptr();
    char **environ = (environptr != NULL) ? *environptr : NULL;

    POSIXC_CWD_SCOPE_OR_RETURN(NULL);

    D(bug("Entering __exec_prepare(\"%s\", %d, %x, %x)\n",
          filename, searchpath, argv, envp
    ));
    /* Sanity check */
    if (filename == NULL || filename[0] == '\0' || argv == NULL)
    {
        errno = EINVAL;
        goto error;
    }
    /* Environment and RunCommand operate on an actual DOS Process. */
    if (FindTask(NULL)->tc_Node.ln_Type != NT_PROCESS)
    {
        errno = ENOSYS;
        goto error;
    }

    /* Use own memory to allocate so that no stdc.library functions need to be called
       exec_pool can also be allocated in __exec_valist2array
    */
    if (!PosixCBase->exec_pool)
        PosixCBase->exec_pool = CreatePool(MEMF_PUBLIC, 1024, 512);
    if (!PosixCBase->exec_pool)
    {
        errno = ENOMEM;
        goto error;
    }

    /* Remember current stdcbase, child may overwrite it and mess up exiting */
    PosixCBase->exec_oldstdcbase = PosixCBase->PosixCBase.StdCBase;

    filename2 = assign_filename(filename, searchpath, PosixCBase);
    if (!filename2)
        goto error;

    if (PosixCBase->flags & PRETEND_CHILD)
    {
        /* forking parent executing child code prior to child taking over */
        return __exec_prepare_pretend_child(filename2, argv, envp, PosixCBase);
    }
    else
    {
        /* exec* without fork or forked child executing exec* */
        return __exec_prepare_regular(filename2, argv, envp, environ, later, PosixCBase);
    }

error:
    __exec_cleanup(PosixCBase);

    return (APTR)NULL;
}

/* The Shell of the program: the calling Process's CLI or, for a thread
   without one (pthreads have none), the CLI of the Process that started the
   program, whose descriptor namespace the thread shares. That Process
   outlives the program's threads; its path is read as it stands, so a
   program that changes its own Shell path meanwhile races with this. */
static struct CommandLineInterface *program_cli(void)
{
    struct Task *me = FindTask(NULL), *program;
    struct __fd_namespace *space;
    struct CommandLineInterface *cli = NULL;

    if (me->tc_Node.ln_Type == NT_PROCESS && (cli = Cli()) != NULL)
        return cli;
    space = __fd_namespace_current();
    if (!space || !space->process_id)
        return NULL;
    Forbid();
    program = FindTaskByPID(space->process_id);
    if (program && program->tc_Node.ln_Type == NT_PROCESS)
        cli = BADDR(((struct Process *)program)->pr_CLI);
    Permit();
    return cli;
}

/* The search path workbench.library keeps for programs that have no Shell,
   which are those started from the desktop. A system without a desktop has
   no such path, and opening the library here must not start one. */
static BPTR workbench_path(void)
{
    struct Library *WorkbenchBase;
    BPTR path = BNULL;
    struct TagItem tags[] =
    {
        { WBCTRLA_DuplicateSearchPath, (IPTR)&path },
        { TAG_DONE, 0 }
    };

    Forbid();
    WorkbenchBase = (struct Library *)FindName(&SysBase->LibList, "workbench.library");
    Permit();
    if (!WorkbenchBase || !(WorkbenchBase = OpenLibrary("workbench.library", 44)))
        return BNULL;
    if (!WorkbenchControlA(NULL, tags))
        path = BNULL;
    CloseLibrary(WorkbenchBase);
    return path;
}

void __exec_free_path(BPTR path)
{
    BPTR *node = BADDR(path);

    while (node)
    {
        BPTR next = node[0];

        UnLock(node[1]);
        FreeVec(node);
        node = BADDR(next);
    }
}

/* A copy of the program's Shell path for NP_Path, in the layout C:Path and
   dos.library use (AllocVec'd pairs of next and lock); the Workbench's path
   when the program has no Shell. BNULL if there is none or memory ran out
   partway: the copy then ends early. */
BPTR __exec_program_path(void)
{
    struct CommandLineInterface *cli = program_cli();
    BPTR path = BNULL, *tail = &path, *old;

    if (!cli)
        return workbench_path();
    for (old = BADDR(cli->cli_CommandDir); old; old = BADDR(old[0]))
    {
        BPTR *node = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);

        if (!node)
            break;
        node[1] = DupLock(old[1]);
        if (!node[1])
        {
            FreeVec(node);
            break;
        }
        *tail = MKBADDR(node);
        tail = &node[0];
    }
    return path;
}

static BOOL search_try(CONST_STRPTR dospath, struct FileInfoBlock *fib,
                       BOOL *noexec, BPTR *found)
{
    BPTR lock = Lock(dospath, SHARED_LOCK);

    if (!lock)
        return FALSE;
    /* FIBF_EXECUTE is active low */
    if (Examine(lock, fib) && fib->fib_DirEntryType < 0)
    {
        if (!(fib->fib_Protection & FIBF_EXECUTE))
        {
            *found = lock;
            return TRUE;
        }
        *noexec = TRUE;
    }
    UnLock(lock);
    return FALSE;
}

/* The form of a PATH value: TRUE for Unix paths joined by ':', FALSE for
   AROS paths joined by ';'. PATH lives in the Process's local variables,
   which children inherit, so a program can receive the form of the other
   convention: the Shells that sshd starts inherit the Unix PATH that
   __posixc_nixmain() builds for it. The value decides, not the caller.
   A ';' only separates AROS entries. Without one, a value whose non-empty
   ':' entries all start with '/' or '.' is Unix: an AROS PATH entry has no
   use for a leading '/' (the parent of the current directory), and the
   volume name an AROS ':' ends does not start with '/' or '.'. Any
   other entry, a volume such as "SYS:C" or a plain relative name, makes the
   value AROS; a relative name means the same in both forms. A value without
   any entry ("", ":") keeps the caller's convention. */
static BOOL path_list_unix(const char *path, BOOL unix_paths)
{
    const char *entry, *next;
    BOOL any = FALSE;

    if (strchr(path, ';'))
        return FALSE;
    for (entry = path; ; entry = next + 1)
    {
        next = strchr(entry, ':');
        if (*entry != '\0' && *entry != ':')
        {
            if (*entry != '/' && *entry != '.')
                return FALSE;
            any = TRUE;
        }
        if (!next)
            break;
    }
    return any ? TRUE : unix_paths;
}

/* Program search shared by execvp(), execlp() and posix_spawnp().

   A name with no '/' and no ':' is looked up, in this order:
   1. each entry of PATH, if PATH is set, in either form whatever the
      caller's convention (path_list_unix()): Unix paths separated by ':',
      a volume written /SYS/C, as POSIX and the PATH that __posixc_nixmain()
      builds from the Shell path, or AROS paths separated by ';', so that a
      volume can be named: SYS:C;Work:bin. An empty entry is the current
      directory; relative entries are relative to the caller's current
      directory.
   2. each directory of the program's Shell command path (C:Path): the
      calling Process's, or for a pthread the program Process's; for a
      program started from the desktop, the Workbench's search path,
   3. C:,
   the order in which the Shell looks after its resident list. The current
   directory is not searched unless PATH names it, as in POSIX. Directories
   and files without the E protection bit are skipped; when only such files
   are found the error is EACCES, otherwise ENOENT.

   On success *result is an absolute path in the caller's path convention,
   allocated with AllocVec(). */
int __exec_search(const char *name, char **result)
{
    POSIXC_CWD_SCOPE_OR_RETURN(ENOMEM);
    char ***environptr = __posixc_get_environptr();
    char **env = environptr ? *environptr : NULL;
    const char *path = NULL;
    BOOL unix_paths = __cwd_runtime_conversion();
    BOOL unix_list;
    BPTR command_path = BNULL;
    struct FileInfoBlock *fib;
    BPTR found = BNULL;
    BOOL noexec = FALSE;
    char *copy = NULL, *buf = NULL, *rest, *entry;
    size_t namelen = strlen(name), size = 0;
    int error = 0, i;

    *result = NULL;
    if (env)
        for (i = 0; env[i]; i++)
            if (strncmp(env[i], "PATH=", 5) == 0)
            {
                path = env[i] + 5;
                break;
            }
    if (!path)
        path = getenv("PATH");

    fib = AllocDosObject(DOS_FIB, NULL);
    if (!fib)
        return ENOMEM;

    if (path)
    {
        copy = AllocVec(strlen(path) + 1, MEMF_ANY);
        if (!copy)
        {
            error = ENOMEM;
            goto done;
        }
        strcpy(copy, path);
        unix_list = path_list_unix(copy, unix_paths);
        for (rest = copy; !found && (entry = strsep(&rest, unix_list ? ":" : ";")); )
        {
            size_t need = strlen(entry) + namelen + 3;
            const char *dospath;

            if (need > size)
            {
                FreeVec(buf);
                size = need;
                buf = AllocVec(size, MEMF_ANY);
                if (!buf)
                {
                    error = ENOMEM;
                    goto done;
                }
            }
            if (unix_list)
            {
                strcpy(buf, *entry ? entry : ".");
                strcat(buf, "/");
                strcat(buf, name);
                dospath = __path_u2a_always(buf);
                if (!dospath)
                    continue;
            }
            else
            {
                strcpy(buf, entry);
                if (!AddPart(buf, name, size))
                    continue;
                dospath = buf;
            }
            search_try((CONST_STRPTR)dospath, fib, &noexec, &found);
        }
    }

    if (!found)
        command_path = __exec_program_path();
    if (!found && command_path)
    {
        BPTR *dir;

        /* By full name: posixc resolves relative names against its own
           current directory, whatever CurrentDir() says. */
        FreeVec(buf);
        size = 1024 + namelen;
        buf = AllocVec(size, MEMF_ANY);
        if (!buf)
        {
            error = ENOMEM;
            goto done;
        }
        for (dir = BADDR(command_path); !found && dir; dir = BADDR(dir[0]))
        {
            if (NameFromLock(dir[1], (STRPTR)buf, size - namelen - 2) &&
                AddPart((STRPTR)buf, name, size))
                search_try((CONST_STRPTR)buf, fib, &noexec, &found);
        }
    }

    if (!found)
    {
        FreeVec(buf);
        size = namelen + 3;
        buf = AllocVec(size, MEMF_ANY);
        if (!buf)
        {
            error = ENOMEM;
            goto done;
        }
        strcpy(buf, "C:");
        strcat(buf, name);
        search_try((CONST_STRPTR)buf, fib, &noexec, &found);
    }

    if (!found)
    {
        error = noexec ? EACCES : ENOENT;
        goto done;
    }

    /* The full name, so that the caller's directory no longer matters. */
    for (size = 256; ; size *= 2)
    {
        FreeVec(buf);
        buf = AllocVec(size, MEMF_ANY);
        if (!buf)
        {
            error = ENOMEM;
            goto done;
        }
        if (NameFromLock(found, (STRPTR)buf, size))
            break;
        if (IoErr() != ERROR_LINE_TOO_LONG || size >= 65536)
        {
            error = ENAMETOOLONG;
            goto done;
        }
    }
    if (unix_paths)
    {
        const char *upath = __path_a2u(buf);
        char *converted = upath ? AllocVec(strlen(upath) + 1, MEMF_ANY) : NULL;

        if (!converted)
        {
            error = upath ? ENOMEM : (errno ? errno : ENOENT);
            goto done;
        }
        strcpy(converted, upath);
        FreeVec(buf);
        buf = converted;
    }
    *result = buf;
    buf = NULL;

done:
    if (found)
        UnLock(found);
    __exec_free_path(command_path);
    FreeVec(buf);
    FreeVec(copy);
    FreeDosObject(DOS_FIB, fib);
    return error;
}

/* The AmigaDOS user shell, the one NewShell opens, is the resident "Shell"
   (L:UserShell-Seg), not a file in C:. exec*() and posix_spawn*() of the bare
   name Shell run it when no file of that name is found: in the calling
   process, which stays the same process (pid) until the shell ends. Without
   arguments, and with interactive standard input, output and error (a
   terminal), it is an interactive shell that reads its commands from
   standard input until EndCLI or end of file. Otherwise it is a background
   shell: it runs its arguments as one command line, as System() does, or
   without arguments the commands on standard input, and ends. As with a
   Unix shell, "Shell -c line" runs the command line given whole, which is
   how programs run a command through $SHELL. Also as there, it finds
   commands in the directories of PATH: they come first in its path. */
static BOOL is_user_shell(const char *name)
{
    return strcasecmp(name, "Shell") == 0;
}

static BOOL user_shell_available(void)
{
    struct Segment *seg;
    BPTR lock;

    Forbid();
    seg = FindSegment((STRPTR)"shell", NULL, TRUE);
    Permit();
    if (seg)
        return TRUE;
    lock = Lock((CONST_STRPTR)"L:UserShell-Seg", SHARED_LOCK);
    if (!lock)
        return FALSE;
    UnLock(lock);
    return TRUE;
}

int __exec_user_shell(const char *name)
{
    return is_user_shell(name) && user_shell_available();
}

static char * assign_filename(const char *filename, int searchpath, struct PosixCIntBase *PosixCBase)
{
    char *found, *copy;
    int error;

    /* Search only for a bare name */
    if (!searchpath || index(filename, '/') != NULL || index(filename, ':') != NULL)
        return (char *)filename;

    error = __exec_search(filename, &found);
    if (error == ENOENT && __exec_user_shell(filename))
        return (char *)filename;
    if (error)
    {
        errno = error;
        return NULL;
    }
    copy = AllocPooled(PosixCBase->exec_pool, strlen(found) + 1);
    if (copy)
        strcpy(copy, found);
    else
        errno = ENOMEM;
    FreeVec(found);
    return copy;
}

static APTR __exec_prepare_pretend_child(char *filename2, char *const argv[], char *const envp[],
        struct PosixCIntBase *PosixCBase)
{
    struct vfork_data *udata = PosixCBase->vfork_data;

    udata->exec_filename = filename2;
    udata->exec_argv = argv;
    udata->exec_envp = envp;

    /* Set this so the child knows that __exec_prepare was called */
    udata->child_executed = 1;

    D(bug("[__exec_prepare_pretend_child] Calling child\n"));
    /* Now call child process, so it will call __exec_prepare */
    SETPARENTSTATE(PARENT_STATE_EXEC_CALLED);
    Signal(udata->child, 1 << udata->child_signal);

    D(bug("[__exec_prepare_pretend_child] Waiting for child to finish __exec_prepare\n"));
    /* __exec_prepare should be finished now on child */
    Wait(1 << udata->parent_signal);
    ASSERTCHILDSTATE(CHILD_STATE_EXEC_PREPARE_FINISHED);
    PRINTSTATE;

    if (!udata->exec_id)
    {
        D(bug("[__exec_prepare_pretend_child] Continue child immediately on error\n"));
        udata->child_executed = 0;
        SETPARENTSTATE(PARENT_STATE_EXEC_DO_FINISHED);
        Signal(udata->child, 1UL << udata->child_signal);
        /* Join consumption of the failed command before reusing its signal
           bit for another exec or _exit. The pretend child remains alive. */
        Wait(1UL << udata->parent_signal);
        ASSERTCHILDSTATE(CHILD_STATE_EXEC_FAILED_READY);
        errno = udata->child_errno;
        return NULL;
    }

    D(bug("[__exec_prepare_pretend_child] Exiting from forked __exec_prepare id=%x, errno=%d\n",
          udata->exec_id, udata->child_errno
    ));

    return (APTR)PosixCBase;
}

static APTR __exec_prepare_regular(char * filename2, char *const argv[], char *const envp[],
        char **environ, BOOL later, struct PosixCIntBase *PosixCBase)
{
    const char *filename2_dos = NULL;
    int argssize = 512;
    struct Process *me;
    struct __cwd_snapshot snapshot;
    BOOL usershell = FALSE;

    if (!__cwd_runtime_snapshot(&snapshot))
    {
        errno = ENOMEM;
        goto error;
    }
    PosixCBase->exec_cwd = DupLock(__cwd_directory_lock(snapshot.cwd));
    if (PosixCBase->exec_cwd)
        PosixCBase->exec_progdir = DupLock(__cwd_directory_lock(snapshot.progdir));
    LONG directory_error = IoErr();
    __cwd_snapshot_release(&snapshot);
    if (!PosixCBase->exec_cwd || !PosixCBase->exec_progdir)
    {
        errno = directory_error ? __stdc_ioerr2errno(directory_error) : ENOMEM;
        goto error;
    }

    filename2_dos = __path_u2a(filename2);
    if (!filename2_dos)
        goto error;

    PosixCBase->exec_args = AllocPooled(PosixCBase->exec_pool, argssize);
    if (!PosixCBase->exec_args)
    {
        errno = ENOMEM;
        goto error;
    }
    PosixCBase->exec_args[0] = '\0';

    /* Let's check if it's a script */
    BPTR fh = Open((CONST_STRPTR)filename2_dos, MODE_OLDFILE);
    if(fh)
    {
        if(FGetC(fh) == '#' && FGetC(fh) == '!')
        {
           char firstline[128], *linebuf, *inter, *interargs = NULL;

            /* It is a script, let's read the first line */
            if(FGets(fh, (STRPTR)firstline, sizeof(firstline) - 1))
            {
                /* delete end of line if present */
                if(firstline[0] && firstline[strlen(firstline)-1] == '\n')
                    firstline[strlen(firstline)-1] = '\0';
                linebuf = firstline;
                while(isblank(*linebuf)) linebuf++;
                if(*linebuf != '\0')
                {
                    /* Interpreter name is here */
                    inter = linebuf;
                    while(*linebuf != '\0' && !isblank(*linebuf)) linebuf++;
                    if(*linebuf != '\0')
                    {
                        *linebuf++ = '\0';
                        while(isblank(*linebuf)) linebuf++;
                        if(*linebuf != '\0')
                            /* Interpreter arguments are here */
                            interargs = linebuf;
                    }

                    /* Add interpeter args and the script name to command line args */
                    char *args[] = {NULL, NULL, NULL};
                    if (interargs)
                    {
                        args[0] = interargs;
                        args[1] = filename2;
                    }
                    else
                    {
                        args[0] = filename2;
                    }
                    PosixCBase->exec_args = appendargs(
                        PosixCBase->exec_args, &argssize, args, PosixCBase->exec_pool
                    );
                    if (!PosixCBase->exec_args)
                    {
                        Close(fh);
                        errno = ENOMEM;
                        goto error;
                    }

                    /* Set file to execute as the script interpreter */
                    filename2 = AllocPooled(PosixCBase->exec_pool, strlen(inter) + 1);
                    if (!filename2)
                    {
                        Close(fh);
                        errno = ENOMEM;
                        goto error;
                    }
                    strcpy(filename2, inter);
                    filename2_dos = __path_u2a(filename2);
                    if (!filename2_dos)
                    {
                        Close(fh);
                        goto error;
                    }
                }
            }
        }
        Close(fh);
    }
    else if (IoErr() == ERROR_OBJECT_NOT_FOUND && is_user_shell(filename2)
             && user_shell_available())
    {
        usershell = TRUE;
    }
    else
    {
        /* Simply assume it doesn't exist */
        errno = __stdc_ioerr2errno(IoErr());
        goto error;
    }

    /* Add arguments to command line args */
    PosixCBase->exec_args = appendargs(PosixCBase->exec_args, &argssize, argv + 1, PosixCBase->exec_pool);
    if (!PosixCBase->exec_args)
    {
        errno = ENOMEM;
        goto error;
    }

    /* End command line args with '\n' */
    if(strlen(PosixCBase->exec_args) > 0)
        PosixCBase->exec_args[strlen(PosixCBase->exec_args) - 1] = '\n';
    else
        strcat(PosixCBase->exec_args, "\n");

    if (usershell)
    {
        if (argv[1] && strcmp(argv[1], "-c") == 0 && argv[2])
        {
            size_t len = strlen(argv[2]);

            PosixCBase->exec_args = AllocPooled(PosixCBase->exec_pool, len + 3);
            if (!PosixCBase->exec_args)
            {
                errno = ENOMEM;
                goto error;
            }
            /* An empty line still makes it a command: one blank line */
            strcpy(PosixCBase->exec_args, len ? argv[2] : " ");
            strcat(PosixCBase->exec_args, "\n");
        }
        /* No program to load: __exec_do_regular() runs the user shell for
           an exec without a seglist. */
        PosixCBase->exec_taskname = (char *)"Shell";
        goto streams;
    }

    /* let's make some sanity tests */
    struct stat st;
    if(stat(filename2, &st) == 0)
    {
        if(!(st.st_mode & S_IXUSR) && !(st.st_mode & S_IXGRP) && !(st.st_mode & S_IXOTH))
        {
            /* file is not executable */
            errno = EACCES;
            goto error;
        }
        if(st.st_mode & S_IFDIR)
        {
            /* it's a directory */
            errno = EACCES;
            goto error;
        }
    }
    else
    {
        /* couldn't stat file */
        goto error;
    }

    /* stat may reuse or resize the path conversion buffer. */
    filename2_dos = __path_u2a(filename2);
    if (!filename2_dos)
        goto error;

    /* Set taskname */
    PosixCBase->exec_taskname = AllocPooled(PosixCBase->exec_pool, strlen(filename2_dos) + 1);
    if (!PosixCBase->exec_taskname)
    {
        errno = ENOMEM;
        goto error;
    }
    strcpy(PosixCBase->exec_taskname, filename2_dos);

    /* PROGDIR: is the directory of the program that runs, as when a Shell
       starts it, not the one of the program that calls exec. */
    BPTR file = Lock((CONST_STRPTR)filename2_dos, SHARED_LOCK);
    if (file)
    {
        BPTR home = ParentDir(file);

        if (home)
        {
            UnLock(PosixCBase->exec_progdir);
            PosixCBase->exec_progdir = home;
        }
        UnLock(file);
    }

    /* Load file to execute, or leave it to __exec_load() */
    if (later)
        PosixCBase->exec_program = open_loadable(PosixCBase->exec_taskname);
    if (!PosixCBase->exec_program)
    {
        int load_error = load_program(PosixCBase, PosixCBase->exec_taskname);

        if (load_error)
        {
            errno = load_error;
            goto error;
        }
    }

streams:
    me = (struct Process *)FindTask(NULL);

    for (unsigned i = 0; i < 3; i++)
    {
        int admission_error = 0;
        PosixCBase->exec_files[i] = __holdfcb(i, &admission_error);
        if (admission_error)
        {
            errno = admission_error;
            goto error;
        }
    }

    /* Also when envp is the program's own environ: a program may have
       changed that array itself, without setenv() or putenv(). */
    if (envp)
    {
        struct MinList tempenv;
        struct LocalVar *lv, *lv2;
        char *const *envit;
        int env_ok = 1;

        /* Remember previous environment variables so they can be put back
         * if something goes wrong
         */
        NEWLIST(&tempenv);
        ForeachNodeSafe(&me->pr_LocalVars, lv, lv2)
        {
            Remove((struct Node *)lv);
            AddTail((struct List *)&tempenv, (struct Node *)lv);
        }

        NEWLIST(&me->pr_LocalVars);
        environ = NULL;

        for (envit = envp; *envit && env_ok; envit++)
            env_ok = putenv(*envit) == 0;

        if (env_ok)
            /* Old vars may be freed */
            ForeachNodeSafe(&tempenv, lv, lv2)
            {
                Remove((struct Node *)lv);
                FreeMem(lv->lv_Value, lv->lv_Len);
                FreeVec(lv);
            }
        else
        {
            /* Free new nodes */
            ForeachNodeSafe(&me->pr_LocalVars, lv, lv2)
            {
                Remove((struct Node *)lv);
                FreeMem(lv->lv_Value, lv->lv_Len);
                FreeVec(lv);
            }

            /* Put old ones back */
            ForeachNodeSafe(&tempenv, lv, lv2)
            {
                Remove((struct Node *)lv);
                AddTail((struct List *)&me->pr_LocalVars, (struct Node *)lv);
            }

            errno = ENOMEM;
            goto error;
        }
    }

    D(bug("[__exec_prepare_regular] Done, returning %p\n", PosixCBase));

    /* Everything OK */
    return (APTR)PosixCBase;

error:
    __exec_cleanup(PosixCBase);

    return (APTR)NULL;
}

static void __exec_do_pretend_child(struct PosixCIntBase *PosixCBase)
{
    /* When exec is called under vfork condition, the PRETEND_CHILD flag is set
       and we need to signal child that exec is called.
    */

    struct vfork_data *udata = PosixCBase->vfork_data;

    D(bug("[__exec_do_pretend_child] PRETEND_CHILD\n"));

    __close_on_exec_fdescs();

    D(bug("[__exec_do_pretend_child] Notify child to call __exec_do\n"));

    /* Signal child that __exec_do is called */
    SETPARENTSTATE(PARENT_STATE_EXEC_DO_FINISHED);
    Signal(udata->child, 1 << udata->child_signal);

    /* Clean up in parent */
    D(bug("[__exec_do_pretend_child] Cleaning up parent\n"));
    __exec_cleanup(PosixCBase);

    /* Continue as parent process */
    D(bug("[__exec_do_pretend_child] Stop running as PRETEND_CHILD\n"));
    _exit(0);

    assert(0); /* Should not be reached */
}

/* Adds the directory to the end of a Shell path, unless it is in it or is
   C:, which a Shell searches after its path anyway. Takes the lock. */
static void shell_path_append(BPTR *path, BPTR dir)
{
    BPTR *tail = path, *node, commands;
    BOOL known = FALSE;

    if (!dir)
        return;
    commands = Lock("C:", SHARED_LOCK);
    if (commands)
    {
        known = SameLock(dir, commands) == LOCK_SAME;
        UnLock(commands);
    }
    for (; !known && *tail; tail = (BPTR *)BADDR(*tail))
        known = SameLock(dir, ((BPTR *)BADDR(*tail))[1]) == LOCK_SAME;
    node = known ? NULL : AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);
    if (!node)
    {
        UnLock(dir);
        return;
    }
    node[1] = dir;
    *tail = MKBADDR(node);
}

/* The path a user shell started by a program searches: the directories of
   PATH, as in any shell that inherits it, then those of the Shell path it
   would have had. Entries for the current directory are left out: a Shell
   looks there first. BNULL without PATH. */
static BPTR shell_path_from_environment(struct CommandLineInterface *cli,
                                        BOOL unix_paths)
{
    const char *value = getenv("PATH");
    struct FileInfoBlock *fib;
    struct Process *me = (struct Process *)FindTask(NULL);
    BPTR path = BNULL, *old;
    char *copy, *rest, *entry;
    APTR window;
    BOOL unix_list;

    if (!value || !*value)
        return BNULL;
    copy = AllocVec(strlen(value) + 1, MEMF_ANY);
    fib = AllocDosObject(DOS_FIB, NULL);
    if (!copy || !fib)
        goto done;
    strcpy(copy, value);
    unix_list = path_list_unix(copy, unix_paths);

    /* No requester for a volume that is not there. */
    window = me->pr_WindowPtr;
    me->pr_WindowPtr = (APTR)-1;
    for (rest = copy; (entry = strsep(&rest, unix_list ? ":" : ";")); )
    {
        const char *name = entry;
        BPTR dir;

        if (!*entry || strcmp(entry, ".") == 0)
            continue;
        if (unix_list && !(name = __path_u2a_always(entry)))
            continue;
        dir = Lock((CONST_STRPTR)name, SHARED_LOCK);
        if (dir && !(Examine(dir, fib) && fib->fib_DirEntryType > 0))
        {
            UnLock(dir);
            dir = BNULL;
        }
        shell_path_append(&path, dir);
    }
    me->pr_WindowPtr = window;
    if (path)
        for (old = BADDR(cli->cli_CommandDir); old; old = BADDR(old[0]))
            shell_path_append(&path, DupLock(old[1]));

done:
    FreeVec(copy);
    if (fib)
        FreeDosObject(DOS_FIB, fib);
    return path;
}

static void __exec_do_regular(struct PosixCIntBase *PosixCBase)
{
    char *oldtaskname;
    struct CommandLineInterface *cli = Cli();
    struct Task *self = FindTask(NULL);
    LONG returncode;

    PosixCBase->flags |= EXEC_PARENT;

    oldtaskname = self->tc_Node.ln_Name;
    self->tc_Node.ln_Name = PosixCBase->exec_taskname;
    SetProgramName((STRPTR)PosixCBase->exec_taskname);


    /* Set standard files to the standard files from arosc */
    fcb *in = PosixCBase->exec_files[STDIN_FILENO];
    fcb *out = PosixCBase->exec_files[STDOUT_FILENO];
    fcb *err = PosixCBase->exec_files[STDERR_FILENO];
    BPTR oldin = BNULL, oldout = BNULL, olderr = BNULL, ownin = BNULL;
    char inchanged = 0, outchanged = 0, errchanged = 0;
    struct Process *me = (struct Process *)FindTask(NULL);

    if(in)
    {
        BPTR inh = in->handle;

        /* RunCommand() puts the arguments in Input()'s buffer, as for a
           Shell command. A terminal that is also standard output or error
           (one pseudo-terminal handle on 0, 1 and 2) would then write
           behind those unread arguments, which DOS cannot give back to a
           terminal, and lose the output. Input() gets a handle of its own
           on the terminal, as a Shell's has. */
        if (inh && IsInteractive(inh)
            && ((out && out->handle == inh) || (err && err->handle == inh)))
        {
            BPTR lock = DupLockFromFH(inh);

            if (lock && !(ownin = OpenFromLock(lock)))
                UnLock(lock);
            if (ownin)
                inh = ownin;
        }
        if (inh != Input())
        {
            oldin = SelectInput(inh);
            inchanged = 1;
        }
    }
    if(out && out->handle != Output())
    {
        oldout = SelectOutput(out->handle);
        outchanged = 1;
    }
    if (err)
    {
        if (me->pr_CES)
        {
            if (me->pr_CES != err->handle)
                errchanged = 1;
        }
        else /* me->pr_CES */
        {
            /* Only replace if stdout != stderr */
            if (out && out->handle != err->handle)
                errchanged = 1;
        }
        if (errchanged)
        {
            olderr = me->pr_CES;
            me->pr_CES = err->handle;
        }
    }

    /* The hosted program's startup/shutdown rewires and then tears down the
       per-task base pointers; our epilogue below (_Exit via the StdCBase
       relwrapper) then jumped through NULL.  Preserve the launcher-owned
       instances across the program's lifetime and restore them afterwards. */
    struct StdCBase *savedstdc = PosixCBase->PosixCBase.StdCBase;
    struct StdCIOBase *savedstdcio = PosixCBase->PosixCBase.StdCIOBase;
    /* RunCommand must inherit the same owned logical directories used while
       preparing the executable, rather than this Process's stale native cwd. */
    BPTR oldcwd = CurrentDir(PosixCBase->exec_cwd);
    BPTR oldprogdir = SetProgramDir(PosixCBase->exec_progdir);
    PosixCBase->exec_cwd = PosixCBase->exec_progdir = BNULL;

    D(bug("[__exec_do_regular] Running program, PosixCBase=%x\n", PosixCBase));
    if (PosixCBase->exec_seglist)
        returncode = RunCommand(
            PosixCBase->exec_seglist,
            /* Launcher tasks (vfork children via CreateNewProc) may have no
               CLI; Cli()==NULL here would be dereferenced at the stack-size
               argument. Fall back to a generous fixed stack in that case. */
            (cli ? cli->cli_DefaultStack * CLI_DEFAULTSTACK_UNIT
                 : 1024 * 1024),
            (STRPTR)PosixCBase->exec_args,
            strlen(PosixCBase->exec_args)
        );
    else
    {
        /* The user shell (see is_user_shell()), in this process */
        BOOL command = PosixCBase->exec_args[0] != '\n';
        BPTR sis = Input(), sos = Output(), ses = me->pr_CES ? me->pr_CES : sos;
        BOOL terminal = sis && sos && IsInteractive(sis) && IsInteractive(sos)
                        && IsInteractive(ses);
        BOOL interactive = terminal && !command;
        /* An interactive Shell on a terminal starts as NewShell starts one:
           S:Shell-Startup runs first (prompt, aliases), then the terminal.
           The Shell owns the script once it has started. */
        BPTR script = interactive ? Open("S:Shell-Startup", MODE_OLDFILE)
                                  : BNULL;
        /* The Shell copies the path of this process, which may belong to
           the Shell the program came from: it gets its own back. */
        BPTR path = cli ? shell_path_from_environment(cli,
                              __cwd_runtime_conversion()) : BNULL;
        BPTR oldpath = BNULL;

        if (path)
        {
            oldpath = cli->cli_CommandDir;
            cli->cli_CommandDir = path;
        }
        returncode = SystemTags(command ? PosixCBase->exec_args : NULL,
                                SYS_Input, (IPTR)sis,
                                SYS_Output, (IPTR)sos,
                                SYS_Error, (IPTR)ses,
                                SYS_ScriptInput, (IPTR)script,
                                SYS_UserShell, TRUE,
                                SYS_Background, !interactive,
                                SYS_CallingProcess, TRUE,
                                NP_Name, (IPTR)"Shell",
                                TAG_END);
        if (path)
        {
            cli->cli_CommandDir = oldpath;
            __exec_free_path(path);
        }
        if (returncode == -1)
        {
            if (script)
                Close(script);
            returncode = 127;
        }
    }

    /* RunCommand() does not Close() standard output so may not flush either.
       So to be sure flush them here */
    Flush(Output());
    if (me->pr_CES)
        Flush(me->pr_CES);

    if(inchanged)
        SelectInput(oldin);
    if (ownin)
        Close(ownin);
    if(outchanged)
        SelectOutput(oldout);
    if(errchanged)
        me->pr_CES = olderr;
    UnLock(CurrentDir(oldcwd));
    UnLock(SetProgramDir(oldprogdir));

    D(bug("[__exec_do_regular] Program ran, PosixCBase=%x, __cwd_runtime_base()=%x\n",
          PosixCBase, __cwd_runtime_base()
      )
    );

    self->tc_Node.ln_Name = oldtaskname;
    SetProgramName((STRPTR)oldtaskname);

    /* Restore into both the entry-time base and whatever base the task
       resolves now: the relwrapper re-fetches the offset table per call, so
       if the hosted program's lifecycle swapped this task's posixc instance,
       the live slot is on the current one. */
    PosixCBase->PosixCBase.StdCBase = savedstdc;
    PosixCBase->PosixCBase.StdCIOBase = savedstdcio;
    {
        struct PosixCIntBase *curbase =
            __cwd_runtime_base();
        if (curbase && curbase != PosixCBase)
        {
            curbase->PosixCBase.StdCBase = savedstdc;
            curbase->PosixCBase.StdCIOBase = savedstdcio;
        }
    }

    __exec_cleanup(PosixCBase);
    
    D(bug("[__exec_do_regular] exiting from __exec()\n"));
    _Exit(returncode);
}


char *const *__exec_valist2array(const char *arg1, va_list list)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    int argc, i;
    static char *no_arg[] = {NULL};
    va_list list2;
    char *argit;
    
    assert(PosixCBase->exec_tmparray == NULL);

    if (arg1 == NULL)
        return no_arg;

    va_copy(list2, list);

    for (argit = va_arg(list, char *), argc = 1;
         argit != NULL;
         argit = va_arg(list, char *)
    )
        argc++;
    
    if (!(PosixCBase->exec_tmparray = malloc((argc+1)*(sizeof(char *)))))
    {
        D(bug("__exec_valist2array: Memory allocation failed\n"));
        va_end(list2);
        return NULL;
    }
    
    PosixCBase->exec_tmparray[0] = (char *)arg1;
    for (argit = va_arg(list2, char *), i = 1;
         i <= argc; /* i == argc will copy the NULL pointer */
         argit = va_arg(list2, char *), i++
    )
    {
        D(bug("arg %d: %x\n", i, argit));
        PosixCBase->exec_tmparray[i] = argit;
    }
   
    va_end(list2);
    
    return PosixCBase->exec_tmparray;
}


void __exec_cleanup_array()
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();

    if (PosixCBase->exec_tmparray)
    {
        free((void *)PosixCBase->exec_tmparray);
        PosixCBase->exec_tmparray = NULL;
    }
}


/* Support functions */
/*********************/

/* Return TRUE if there are any white spaces in the string */
static BOOL containswhite(const char *str)
{
    while(*str != '\0')
        if(isspace(*str++)) return TRUE;
    return FALSE;
}

/* Escape the string and quote it */
static char *escape(const char *str)
{
    const char *strptr = str;
    char *escaped, *escptr;
    /* Additional two characters for '"', and one for '\0' */
    int bufsize = strlen(str) + 3;
    /* Take into account characters to ecape */
    while(*strptr != '\0')
    {
        switch(*strptr++)
        {
        case '\n':
        case '"':
        case '*':
            bufsize++;
        }
    }
    escptr = escaped = (char*) malloc(bufsize);
    if(!escaped)
        return NULL;
    *escptr++ = '"';
    for(strptr = str; *strptr != '\0'; strptr++)
    {
        switch(*strptr)
        {
        case '\n':
        case '"':
        case '*':
            *escptr++ = '*';
            *escptr++ = (*strptr == '\n' ? 'N' : *strptr);
            break;
        default:
            *escptr++ = *strptr;
            break;
        }
    }
    *escptr++ = '"';
    *escptr = '\0';
    return escaped;
}

/* Append arg string to argptr increasing argptr if needed */
static char *appendarg(char *argptr, int *argptrsize, const char *arg, APTR pool)
{
    while(strlen(argptr) + strlen(arg) + 2 > *argptrsize)
    {
        char *argptr2;
        int argptrsize2 = 2*(*argptrsize);

        argptr2 = AllocPooled(pool, argptrsize2);
        if(!argptr2)
        {
            FreePooled(pool, argptr, *argptrsize);
            return NULL;
        }
        strcpy(argptr2, argptr);
        FreePooled(pool, argptr, *argptrsize);
        argptr = argptr2;
        *argptrsize = argptrsize2;
    }
    strcat(argptr, arg);
    strcat(argptr, " ");
    
    return argptr;
}

static char *appendargs(char *argptr, int *argssizeptr, char *const args[], APTR pool)
{
    char *const *argsit;
    
    for (argsit = args; *argsit && argptr; argsit++)
    {
        /* DOS treats a leading quote as syntax, and skips unquoted empties. */
        if (**argsit == '\0' || **argsit == '"' || containswhite(*argsit))
        {
            char *escaped = escape(*argsit);
            if(!escaped)
            {
                FreePooled(pool, argptr, *argssizeptr);
                return NULL;
            }
            argptr = appendarg(argptr, argssizeptr, escaped, pool);
            free(escaped);
        }
        else
            argptr = appendarg(argptr, argssizeptr, *argsit, pool);
    }
    
    return argptr;
}

static void __exec_cleanup(struct PosixCIntBase *PosixCBase)
{
    int saved_errno = errno;
    D(bug("[__exec_cleanup] me(%x)\n", FindTask(NULL)));
    for (unsigned i = 0; i < 3; i++)
    {
        if (PosixCBase->exec_files[i])
            __releasefcb(PosixCBase->exec_files[i]);
        PosixCBase->exec_files[i] = NULL;
    }
    if (PosixCBase->exec_cwd)
    {
        UnLock(PosixCBase->exec_cwd);
        PosixCBase->exec_cwd = BNULL;
    }
    if (PosixCBase->exec_progdir)
    {
        UnLock(PosixCBase->exec_progdir);
        PosixCBase->exec_progdir = BNULL;
    }

    if (PosixCBase->exec_program)
    {
        Close(PosixCBase->exec_program);
        PosixCBase->exec_program = BNULL;
    }

    if (PosixCBase->exec_pool)
    {
        DeletePool(PosixCBase->exec_pool);
        PosixCBase->exec_pool = NULL;
    }
    if (PosixCBase->exec_seglist)
    {
        UnLoadSeg(PosixCBase->exec_seglist);
        PosixCBase->exec_seglist = (BPTR)NULL;
    }

    if (PosixCBase->exec_oldstdcbase)
    {
        PosixCBase->PosixCBase.StdCBase = PosixCBase->exec_oldstdcbase;
        PosixCBase->exec_oldstdcbase = NULL;
    }
    errno = saved_errno;
}
