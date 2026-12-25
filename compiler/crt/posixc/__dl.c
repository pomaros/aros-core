/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    Desc: internals of dlopen(), dlsym(), dlclose() and dlerror()
*/

#include <aros/cpu.h>
#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdlib.h>
#include <string.h>

#include "__dl.h"
#include "__fd_namespace.h"
#include "__fdesc.h"

/* stdc internals, as __optionallibs.c uses them: the program's exit list,
   which stdc's __callexitfuncs drains after main(). */
#include "__stdc_intbase.h"
#include "__exitfunc.h"

const char __dl_self[1];

struct __dl_space *__dl_space(void)
{
    struct __fd_namespace *process = __fd_namespace_current();
    struct __dl_space *space;

    if (process == NULL)
        return NULL;
    ObtainSemaphore(&process->guard);
    space = process->dl;
    if (space == NULL)
    {
        space = AllocVec(sizeof(*space), MEMF_PUBLIC | MEMF_CLEAR);
        if (space != NULL)
        {
            InitSemaphore(&space->sem);
            NEWLIST((struct List *)&space->modules);
            NEWLIST((struct List *)&space->errors);
            process->dl = space;
        }
    }
    ReleaseSemaphore(&process->guard);
    return space;
}

static void __dl_free_errors(struct __dl_space *space)
{
    struct __dl_error *record;

    while ((record = (struct __dl_error *)REMHEAD((struct List *)&space->errors)) != NULL)
        FreeVec(record);
}

/* The exit list has unloaded the modules. One that is still here had no
   exit list to go to: its code stays in memory, as nothing tells who is in it. */
void __dl_release_namespace(struct __fd_namespace *process)
{
    struct __dl_space *space = process->dl;

    process->dl = NULL;
    if (space == NULL)
        return;
    __dl_free_errors(space);
    FreeVec(space);
}

/* The calling task's record, made on first use if make is TRUE. Call with
   sem held. */
static struct __dl_error *__dl_taskerror(struct __dl_space *space, BOOL make)
{
    struct Task *me = FindTask(NULL);
    struct __dl_error *record;

    ForeachNode(&space->errors, record)
    {
        if (record->task == me)
            return record;
    }
    if (!make)
        return NULL;
    record = AllocVec(sizeof(*record), MEMF_ANY | MEMF_CLEAR);
    if (record != NULL)
    {
        record->task = me;
        ADDTAIL((struct List *)&space->errors, (struct Node *)record);
    }
    return record;
}

void __dl_seterror(const char *what, const char *why)
{
    struct __dl_space *space = __dl_space();
    struct __dl_error *record;

    if (space == NULL)
        return;
    ObtainSemaphore(&space->sem);
    record = __dl_taskerror(space, TRUE);
    if (record != NULL)
    {
        char *buf = record->text;
        size_t size = sizeof(record->text), used = 0;

        buf[0] = '\0';
        if (what != NULL)
        {
            strncpy(buf, what, size - 1);
            buf[size - 1] = '\0';
            used = strlen(buf);
            if (used + 2 < size)
            {
                strcpy(buf + used, ": ");
                used += 2;
            }
        }
        strncpy(buf + used, why, size - 1 - used);
        buf[size - 1] = '\0';
        record->pending = TRUE;
    }
    ReleaseSemaphore(&space->sem);
}

char *__dl_takeerror(void)
{
    struct __dl_space *space = __dl_space();
    struct __dl_error *record;
    char *text = NULL;

    if (space == NULL)
        return NULL;
    ObtainSemaphore(&space->sem);
    record = __dl_taskerror(space, FALSE);
    if (record != NULL && record->pending)
    {
        /* The text stays where it is until this task's next failure. */
        record->pending = FALSE;
        text = record->text;
    }
    ReleaseSemaphore(&space->sem);
    return text;
}

const UBYTE *__dl_code(BPTR seglist)
{
    const UBYTE *code = (const UBYTE *)BADDR(seglist) + sizeof(BPTR);
    struct FullJumpVec jump;

    /* The hunk's data follows a ULONG and a BPTR: copy, never assume the
       vector's alignment. */
    memcpy(&jump, code, sizeof(jump));
#if defined(__aarch64__)
    if (jump.jmp == 0xd61f020058000050UL)       /* ldr x16,#8 ; br x16 */
        return (const UBYTE *)jump.vec;
#elif defined(__x86_64__)
    if (jump.movabsq == 0xBB49 && jump.jmp1 == 0xFF41 && jump.jmp2 == 0xE3)
        return (const UBYTE *)jump.vec;
#endif
    return code;
}

struct __dl_module *__dl_find(struct __dl_space *space, void *handle)
{
    struct __dl_module *module;

    ForeachNode(&space->modules, module)
    {
        if ((void *)module == handle)
            return module;
    }
    return NULL;
}

void __dl_unload(struct __dl_module *module)
{
    D(bug("[dl] unload %s\n", module->path));
    module->desc->dm_Expunge();
    UnLoadSeg(module->seglist);
    FreeVec(module);
}

void *__dl_lookup(const struct AROSDLModule *desc, const char *name)
{
    ULONG low = 0, high = desc->dm_ExportCount;

    while (low < high)
    {
        ULONG mid = low + (high - low) / 2;
        int order = strcmp(name, desc->dm_Exports[mid].de_Name);

        if (order == 0)
            return desc->dm_Exports[mid].de_Address;
        if (order < 0)
            high = mid;
        else
            low = mid + 1;
    }
    return NULL;
}

/* Unloads what the program left loaded, newest first. Runs from the exit
   list, after the program's own exit functions registered after the first
   dlopen(): a module holds the C library open from its Init, so the
   library's close would never come to do it. */
static void __dl_release_all(int status, void *arg)
{
    struct __dl_space *space = (struct __dl_space *)arg;
    struct __dl_module *module;

    (void)status;
    ObtainSemaphore(&space->sem);
    while ((module = (struct __dl_module *)REMTAIL((struct List *)&space->modules)) != NULL)
        __dl_unload(module);
    __dl_free_errors(space);
    space->release = NULL;
    ReleaseSemaphore(&space->sem);
}

void __dl_queue_release(struct __dl_space *space)
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();
    struct AtExitNode *aen;

    /* Without a program C library base there is no exit list: the modules
       then stay until their last dlclose(). */
    if (space->release != NULL || StdCBase == NULL)
        return;
    aen = malloc(sizeof(*aen));
    if (aen == NULL)
        return;
    aen->node.ln_Type = AEN_ON;
    aen->func.on.fn = __dl_release_all;
    aen->func.on.arg = space;
    ADDHEAD((struct List *)&StdCBase->atexit_list, (struct Node *)aen);
    space->release = aen;
}
