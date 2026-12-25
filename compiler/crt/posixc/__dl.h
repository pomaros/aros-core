#ifndef ___DL_H
#define ___DL_H
/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    Desc: internals of dlopen(), dlsym(), dlclose() and dlerror()
*/

#include <dos/dos.h>
#include <exec/lists.h>
#include <exec/nodes.h>
#include <exec/semaphores.h>
#include <aros/dlmodule.h>

#include "__posixc_intbase.h"

/* What the program loaded. It hangs off the descriptor namespace, which a
   Process shares with its pthread workers and which outlives each of them:
   a module belongs to the program, whichever thread loaded it. */
struct __dl_space
{
    struct SignalSemaphore      sem;
    struct MinList              modules;    /* struct __dl_module */
    struct MinList              errors;     /* struct __dl_error, one per task that had one */
    APTR                        release;    /* the exit-list node that unloads them, queued once */
};

/* One loaded module, in the program's list; the space's sem guards it. */
struct __dl_module
{
    struct MinNode              node;
    BPTR                        seglist;
    const struct AROSDLModule  *desc;
    ULONG                       refs;
    BOOL                        nodelete;
    char                        path[];     /* the module's full DOS name */
};

/* dlopen(NULL) returns this handle; dlsym() then searches every module. */
extern const char __dl_self[];
#define __DL_SELF ((void *)__dl_self)

/* The program's space, made at the first need; NULL without memory. */
struct __dl_space *__dl_space(void);
/* The program's last thread is gone (__fdesc.c). */
void __dl_release_namespace(struct __fd_namespace *space);
/* The calling task's dlerror() record. */
struct __dl_error
{
    struct MinNode  node;
    struct Task    *task;
    BOOL            pending;
    char            text[256];
};

/* Sets the text the calling task's next dlerror() returns. what may be
   NULL; the text is "what: why" otherwise. */
void __dl_seterror(const char *what, const char *why);
/* The calling task's pending text, now no longer pending, or NULL. */
char *__dl_takeerror(void);
/* The module handle names in the program's list, or NULL. Call with sem held. */
struct __dl_module *__dl_find(struct __dl_space *space, void *handle);
/* The start of the code in the first hunk: LoadSeg() puts a FullJumpVec to
   the aligned code there when a code section needs alignment, and the
   module's entry and mark are where that jump leads. */
const UBYTE *__dl_code(BPTR seglist);
/* Runs the module's Expunge, unloads it and frees the node. */
void __dl_unload(struct __dl_module *module);
/* The export named name in module, or NULL: a bisection of the table. */
void *__dl_lookup(const struct AROSDLModule *desc, const char *name);
/* Queues the release of every module on the program's exit list, once. */
void __dl_queue_release(struct __dl_space *space);

#endif /* ___DL_H */
