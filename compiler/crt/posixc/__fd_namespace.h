/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1. */
#ifndef POSIXC_FD_NAMESPACE_H
#define POSIXC_FD_NAMESPACE_H
#include <exec/types.h>
#include <exec/semaphores.h>

struct _fdesc;
struct Library;
struct __posixc_children;
struct __posixc_sigproc;
struct __dl_space;
/* No creator Task, Process, library base, or private allocation pool is
 * borrowed. Each attached runtime owns a reference. A pre-creation admission
 * must retain its reference before publishing the context to a new Task. */
struct __fd_namespace {
    ULONG references;
    ULONG process_id; /* immutable identity, never a borrowed creator Task */
    struct SignalSemaphore guard;
    int slots;
    struct _fdesc **array;
    struct Library *registry;
    /* fd.library is looked for once, at the first need: while registry is
       set, every slot above 2 holding a descriptor or a reservation holds
       one fd.library reference of its own (__getfdslot()), which close()
       and the table's disposal release. */
    BOOL registry_tried;
    ULONG program;  /* fd.library's identity of the process, or 0 */
    struct SignalSemaphore map_guard;
    struct __posixc_map *maps;
    struct __posixc_children *children; /* posix_spawn() children, lazily */
    struct __posixc_sigproc *sigproc;   /* the process: __posixc_signal.c */
    struct __dl_space *dl;      /* what dlopen() loaded: __dl.c, lazily */
    /* A thread of the process was frozen for good (__fd_abandon()): what
       it is inside of stays, its mappings included. */
    BOOL frozen_threads;
};
void __posixc_mman_release_namespace(struct __fd_namespace *space);
struct __fd_namespace *__fd_namespace_create(ULONG process_id);
BOOL __fd_namespace_retain(struct __fd_namespace *space);
/* Called after the last admission/instance reference is gone. The callback
 * receives the owned registry and array index, never a creator base. Owner
 * finalization runs once before descriptor disposal, outside the table guard. */
void __fd_namespace_release(struct __fd_namespace *space,
    void (*dispose)(struct _fdesc *, struct Library *, int),
    void (*finalize_owner)(struct __fd_namespace *));
#endif
