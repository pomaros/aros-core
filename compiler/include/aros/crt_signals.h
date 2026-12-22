#ifndef AROS_CRT_SIGNALS_H
#define AROS_CRT_SIGNALS_H

/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Desc: the C runtime's signal provider, version 4.

    stdc.library holds signal(), raise(), abort() and exit(). Signals that
    one program sends another (kill()), the signal mask of each thread and
    the threads of a process belong to the POSIX runtime, posixc.library.
    That runtime publishes one provider in a permanent public registry (a
    named semaphore in SysBase->SemaphoreList) when it is loaded and
    withdraws it (NULL) before it is expunged; stdc then hands signal
    actions, raise() and the exit of a thread to it for the tasks that are
    part of one of its processes. A task the provider does not know
    (sp_Current() returns NULL), a program that never opened the POSIX
    runtime for instance, keeps stdc's own table: its handlers run from
    raise() only. The two libraries may be loaded and expunged in any
    order: the registry outlives both.

    Rules:
    - sp_Current() runs under the registry semaphore, held shared: no
      waiting, no library opens. The handle it returns stays valid while
      the calling task keeps its POSIX runtime open, which it does for the
      whole stdc call; stdc calls the other hooks with it after releasing
      the semaphore.
    - sp_Raise() may not return: the default action of a signal ends the
      process, and a thread that is not the program's ends through the
      threading library's function (sp_SetThreadExit()).
    - The provider structure and its hooks stay valid and unchanged until
      it is withdrawn. Withdrawing takes the semaphore exclusively, so it
      waits for every sp_Current() in progress.
    - The registry keeps its name across versions; a caller uses a hook
      added by a later version only when sp_Version says the provider has
      it (sp_Deliver: version 2, sp_Interrupted: version 3,
      sp_ProgramStart: version 4).
    - The provider wakes a thread for a POSIX signal with CRT_SIGNALS_WAKE,
      the break signal. A library that ends its own waits on the break
      (bsdsocket.library returns EINTR) and leaves it set for the caller
      hands it to the provider before it returns (sp_Interrupted).
*/

#include <exec/types.h>
#include <exec/nodes.h>
#include <exec/semaphores.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <aros/types/__sighandler_t.h>
/* the SemaphoreList guards, __crt_tc_namespace_enter()/_leave() */
#include <aros/crt_thread_context.h>

#define CRT_SIGNALS_SEMNAME "crt.signals.v1"
#define CRT_SIGNALS_VERSION 4

/* The Exec signal that wakes a thread for a POSIX signal. */
#define CRT_SIGNALS_WAKE SIGBREAKF_CTRL_C

struct CRTSignalProvider
{
    ULONG sp_Version;   /* CRT_SIGNALS_VERSION */

    /* The calling task's process, or NULL. */
    APTR (*sp_Current)(void);

    /* signal(): the action of sig becomes handler (SIG_DFL, SIG_IGN or a
       function); *old receives the previous one. 0 or an errno value. */
    int (*sp_Signal)(APTR process, int sig, __sighandler_t *handler,
                     __sighandler_t **old);

    /* raise(): sig is sent to the calling thread and delivered before the
       call returns unless the thread blocks it. 0 or an errno value. */
    int (*sp_Raise)(APTR process, int sig);

    /* exit() (normal) or _Exit() in a task of the process that is not the
       one that started the program: the process ends with code, through
       the task that started it. Returns; the caller then ends its task. */
    void (*sp_Exit)(APTR process, int normal, int code);

    /* How a thread that is not the one that started the program ends: the
       threading library's function, which ends the calling thread and
       returns only when it cannot, or NULL. Called by such a thread it is
       about that thread alone, and comes before what the program's task
       set for the threads that set none. */
    void (*sp_SetThreadExit)(APTR process, void (*threadexit)(int code));

    /* The task that started the program has run its exit functions: the
       other threads of the process stop at their next delivery point. */
    void (*sp_ProgramEnd)(APTR process);

    /* Version 2. Deliver the signals pending for the calling thread that it
       does not block, as at any delivery point of the runtime: handlers run
       here, and the default action of a signal ends the process and does
       not return. The caller holds nothing.
       stdc calls it in the task that started the program when the program
       ends (main() returned, exit(), _Exit(), abort()), before the exit
       functions run: a wait in another library (a bsdsocket call that
       returned EINTR) took the wake signal of a POSIX signal without
       delivering it, and a program that then ends must not end normally.
       Ended by a signal, the program enters its exit path again,
       abnormally. */
    void (*sp_Deliver)(APTR process);

    /* Version 3. A call of another library that waited (a bsdsocket call)
       returns with CRT_SIGNALS_WAKE set: the wait ended on it, or it came
       while the call ran. The provider takes it as its own waits do (a
       break no kill() explains is a SIGINT for the program's task) and
       delivers as sp_Deliver does: a handler runs here, before the call
       returns, and the default action ends the process at the
       interruption. A break that is no POSIX signal for the calling thread
       is set again. The caller holds nothing; its call still returns what
       it returned (EINTR for an interrupted one). */
    void (*sp_Interrupted)(APTR process);

    /* Version 4. The calling task starts a program (stdc's program startup,
       before main()). What the process's runtime holds from then on and
       still holds when the program has ended (sp_ProgramEnd) is held by
       the libraries the program loaded, which outlive it; the process ends
       with the program all the same. */
    void (*sp_ProgramStart)(APTR process);
};

/* The public registry. Never freed. */
struct CRTSignals
{
    struct SignalSemaphore          cs_Sem;
    const struct CRTSignalProvider *cs_Provider;
    char                            cs_Name[sizeof(CRT_SIGNALS_SEMNAME)];
};

/* The registry, created on demand when create. The first fully built
   candidate is published under the namespace write lock; no duplicate is
   ever visible. */
static inline struct CRTSignals *CRTSignalsGet(BOOL create)
{
    struct CRTSignals *reg, *candidate;
    struct Library *namespace_base;

    if (!__crt_tc_namespace_enter(&namespace_base, SPINLOCK_MODE_READ))
        return NULL;
    reg = (struct CRTSignals *)FindName(&SysBase->SemaphoreList, CRT_SIGNALS_SEMNAME);
    __crt_tc_namespace_leave(namespace_base);
    if (reg || !create)
        return reg;

    candidate = (struct CRTSignals *)AllocMem(sizeof(*candidate), MEMF_PUBLIC | MEMF_CLEAR);
    if (!candidate)
        return NULL;
    InitSemaphore(&candidate->cs_Sem);
    CopyMem((APTR)CRT_SIGNALS_SEMNAME, candidate->cs_Name, sizeof(candidate->cs_Name));
    candidate->cs_Sem.ss_Link.ln_Name = candidate->cs_Name;
    if (!__crt_tc_namespace_enter(&namespace_base, SPINLOCK_MODE_WRITE))
    {
        FreeMem(candidate, sizeof(*candidate));
        return NULL;
    }
    reg = (struct CRTSignals *)FindName(&SysBase->SemaphoreList, CRT_SIGNALS_SEMNAME);
    if (!reg)
    {
        /* AddSemaphore() would initialise the semaphore again. */
        Enqueue(&SysBase->SemaphoreList, &candidate->cs_Sem.ss_Link);
        reg = candidate;
        candidate = NULL;
    }
    __crt_tc_namespace_leave(namespace_base);
    if (candidate)
        FreeMem(candidate, sizeof(*candidate));
    return reg;
}

/* Publish (provider) or withdraw (NULL) the provider. FALSE without a
   registry or for a provider of another version. */
static inline BOOL CRTSignalsSetProvider(const struct CRTSignalProvider *provider)
{
    struct CRTSignals *reg;

    if (provider && provider->sp_Version != CRT_SIGNALS_VERSION)
        return FALSE;
    reg = CRTSignalsGet(provider != NULL);
    if (!reg)
        return provider == NULL;
    ObtainSemaphore(&reg->cs_Sem);
    reg->cs_Provider = provider;
    ReleaseSemaphore(&reg->cs_Sem);
    return TRUE;
}

#endif /* AROS_CRT_SIGNALS_H */
