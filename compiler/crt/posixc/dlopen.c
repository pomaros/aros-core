/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    POSIX.1-2008 function dlopen().
*/

#include <aros/asmcall.h>
#include <aros/debug.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#include LC_LIBDEFS_FILE
#include "__dl.h"
#include "__upath.h"

/* Writes the full DOS name of the first candidate that exists into out
   and returns TRUE. A name with a ':' or '/' is used as given; any other is
   looked for in PROGDIR: and then LIBS:dl/, first as given and then without
   its trailing version numbers ("libvulkan.so.1" -> "libvulkan.so"). */
static BOOL __dl_resolve(const char *file, char *out, LONG size)
{
    char base[256], candidate[300];
    static const char *const dirs[] = { "PROGDIR:", "LIBS:dl/" };
    int pass, d;

    if (strchr(file, ':') != NULL || strchr(file, '/') != NULL)
    {
        BPTR lock = Lock((CONST_STRPTR)file, SHARED_LOCK);
        BOOL named = FALSE;

        if (lock != BNULL)
        {
            named = NameFromLock(lock, (STRPTR)out, size);
            UnLock(lock);
        }
        return named;
    }

    if (strlen(file) >= sizeof(base))
        return FALSE;
    strcpy(base, file);
    for (pass = 0; pass < 2; pass++)
    {
        if (pass == 1)
        {
            /* Strip ".N" groups that follow ".so". */
            char *so = strstr(base, ".so.");
            if (so == NULL)
                break;
            so[3] = '\0';
        }
        for (d = 0; d < 2; d++)
        {
            BPTR lock;

            snprintf(candidate, sizeof(candidate), "%s%s", dirs[d], base);
            lock = Lock((CONST_STRPTR)candidate, SHARED_LOCK);
            if (lock != BNULL)
            {
                BOOL named = NameFromLock(lock, (STRPTR)out, size);
                UnLock(lock);
                if (named)
                    return TRUE;
            }
        }
    }
    return FALSE;
}

/*****************************************************************************

    NAME */
#include <dlfcn.h>

        void *dlopen(

/*  SYNOPSIS */
        const char *file,
        int mode)

/*  FUNCTION
        Loads a module linked with dlmodule-link and returns a handle for
        dlsym() and dlclose(). A module already loaded by this process is not
        loaded again: its reference count grows and the same handle returns.

    INPUTS
        file - the module: a name with a ':' or '/' is a path; any other name
               is looked for in PROGDIR: and then LIBS:dl/, as given and
               without trailing version numbers after ".so". NULL returns a
               handle with which dlsym() searches every loaded module.
        mode - RTLD_LAZY or RTLD_NOW, with RTLD_LOCAL (the default),
               RTLD_NOLOAD and RTLD_NODELETE. RTLD_GLOBAL is refused.

    RESULT
        The handle, or NULL with the reason in dlerror().

    NOTES
        The first dlopen() of a module runs its initialisation in the
        calling task: the libraries it opens automatically and its
        constructors. The module belongs to the program from then on, with the
        program's C library: any thread can use its handle, and it outlives
        the thread that loaded it. Symbols are bound at load time, so
        RTLD_LAZY and RTLD_NOW are the same. A module never binds
        to another module's symbols, so RTLD_GLOBAL, which would promise
        that, is refused. Handles are counted: a module unloads at its last
        dlclose(), and pointers into it are then invalid. Modules still
        loaded when the program ends are unloaded after its exit functions.

    EXAMPLE

    BUGS

    SEE ALSO
        dlsym(), dlclose(), dlerror()

    INTERNALS
        A module is a LoadSeg() object whose first hunk starts with a branch
        over AROS_DLMODULE_MAGIC; see <aros/dlmodule.h>.

******************************************************************************/
{
    /* The base the program is linked with, not the calling thread's own: a
       call through a base makes it the current one. */
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    struct __GM_Loan loan;
    struct __dl_space *space = __dl_space();
    struct __dl_module *module;
    const struct AROSDLModule *desc;
    const ULONG *mark;
    char path[512];
    const char *afile;
    BPTR seglist;
    struct StdCBase *program_stdc;
    struct StdCIOBase *program_stdcio;
    BOOL initialised;

    if (mode & RTLD_GLOBAL)
    {
        /* No module binds to another module's symbols: refuse rather than
           pretend. */
        __dl_seterror(NULL, "RTLD_GLOBAL is not supported");
        return NULL;
    }
    if (mode & ~(RTLD_LAZY | RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE))
    {
        __dl_seterror(NULL, "invalid mode");
        return NULL;
    }
    if (file == NULL)
        return __DL_SELF;

    afile = __path_u2a(file);
    if (afile == NULL || !__dl_resolve(afile, path, sizeof(path)))
    {
        __dl_seterror(file, "cannot find the module");
        return NULL;
    }

    if (space == NULL)
        return NULL;
    ObtainSemaphore(&space->sem);
    ForeachNode(&space->modules, module)
    {
        if (strcmp(module->path, path) == 0)
        {
            module->refs++;
            if (mode & RTLD_NODELETE)
                module->nodelete = TRUE;
            ReleaseSemaphore(&space->sem);
            return module;
        }
    }
    if (mode & RTLD_NOLOAD)
    {
        ReleaseSemaphore(&space->sem);
        __dl_seterror(file, "not loaded");
        return NULL;
    }

    seglist = LoadSeg((CONST_STRPTR)path);
    if (seglist == BNULL)
    {
        char why[80];

        Fault(IoErr(), NULL, (STRPTR)why, sizeof(why));
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, why);
        return NULL;
    }

    /* Never call into an ordinary program: check the mark first. */
    mark = (const ULONG *)(__dl_code(seglist) + AROS_DLMODULE_MARK_OFFSET);
    if (mark[0] != AROS_DLMODULE_MAGIC || mark[1] != AROS_DLMODULE_VERSION)
    {
        UnLoadSeg(seglist);
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, "not a dlopen module");
        return NULL;
    }
    desc = (const struct AROSDLModule *)AROS_UFC3(IPTR,
        (APTR)((UBYTE *)BADDR(seglist) + sizeof(BPTR)),
        AROS_UFCA(STRPTR, NULL, A0),
        AROS_UFCA(ULONG, AROS_DLMODULE_MAGIC, D0),
        AROS_UFCA(struct ExecBase *, SysBase, A6));
    if (desc == NULL || (IPTR)desc == RETURN_FAIL
        || desc->dm_Magic != AROS_DLMODULE_MAGIC || desc->dm_Version != AROS_DLMODULE_VERSION)
    {
        UnLoadSeg(seglist);
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, "the module has no valid descriptor");
        return NULL;
    }

    module = AllocVec(sizeof(*module) + strlen(path) + 1, MEMF_ANY | MEMF_CLEAR);
    if (module == NULL)
    {
        UnLoadSeg(seglist);
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, "out of memory");
        return NULL;
    }
    /* The module makes its calls through the bases its startup opens. They
       are the program's, whichever thread loads it: a thread's own posixc
       base ends with the thread, while the module stays.
       Its startup names its own stdc and stdcio bases in that base, as a
       program's does (posixc_startup.c). Undo that: with the module's, which
       no program was started on, signals would wait for a program to start
       and exit() would find none. */
    if (!__GM_LendBase(PosixCBase, &loan))
    {
        FreeVec(module);
        UnLoadSeg(seglist);
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, "the caller's C library has ended");
        return NULL;
    }
    program_stdc = PosixCBase->PosixCBase.StdCBase;
    program_stdcio = PosixCBase->PosixCBase.StdCIOBase;
    initialised = desc->dm_Init();
    PosixCBase->PosixCBase.StdCBase = program_stdc;
    PosixCBase->PosixCBase.StdCIOBase = program_stdcio;
    __GM_ReturnBase(PosixCBase, &loan);
    if (!initialised)
    {
        FreeVec(module);
        UnLoadSeg(seglist);
        ReleaseSemaphore(&space->sem);
        __dl_seterror(path, "the module's initialisation failed");
        return NULL;
    }
    module->seglist = seglist;
    module->desc = desc;
    module->refs = 1;
    module->nodelete = (mode & RTLD_NODELETE) ? TRUE : FALSE;
    strcpy(module->path, path);
    ADDTAIL((struct List *)&space->modules, (struct Node *)module);
    __dl_queue_release(space);
    ReleaseSemaphore(&space->sem);

    D(bug("[dl] loaded %s, %u exports\n", path, (unsigned)desc->dm_ExportCount));
    return module;
}
