/*
    Copyright (C) 2008-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/stdc.h>
#include <exec/exec.h>
#include <exec/tasks.h>
#include <exec/alerts.h>
#include <dos/dos.h>
#include <libraries/stdc.h>
#include <aros/cpu.h>
#include <aros/startup.h>

#include <sys/types.h>
#include <unistd.h>
#include <setjmp.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

#include "__posixc_intbase.h"
#include "__posixc_env.h"
#include "__fdesc.h"
#include "__vfork.h"
#include "__exec.h"


#define VFORK_USE_INLINECOPY
#if defined(VFORK_USE_INLINECOPY)
/* NB: use (IPTR)(a)/(IPTR)(b), NOT (IPTR)(&a)/(&b).  jmp_buf is an array type
 * (struct __jmp_buf[1]), so a jmp_buf function parameter (e.g. __vfork's 'env')
 * decays to a pointer; &env is then the address of the pointer VARIABLE (stack
 * garbage), not the jmp_buf it points to.  An array argument decays to its data
 * address and a pointer argument already is that address, so dropping the '&'
 * is correct for every caller (arrays and decayed pointers alike).  With '&'
 * the saved context copied from a decayed 'env' was corrupt, so the subsequent
 * vfork_longjmp() jumped through a bad frame -> SP out of stack limits / SIGSEGV
 * whenever a program (e.g. git) called fork(). */
#define _VFORK_COPYENV(a,b) \
({ \
    int _i; \
    for (_i = 0; _i < sizeof(jmp_buf); _i++) \
        *((UBYTE *)((IPTR)(a) + _i)) = *((UBYTE *)((IPTR)(b) + _i)); \
})
#else
#define _VFORK_COPYENV(a,b)      *(a) = *(b)
#endif

/*****************************************************************************

    NAME
#include <unistd.h>

        pid_t vfork(

    SYNOPSIS
        void)

    FUNCTION
        Function to create a subprocess of the current process.

        This is there to ease porting of software using the fork()/vfork()
        POSIX functions. Due to a different memory and process model, fork()
        is not implemented at the moment in the C library. vfork() is provided
        with some extended functionality. In the POSIX standard the only
        guaranteed functionality for vfork() is to have an exec*() function or
        exit() called right after the vfork() in the child.

        Extra functionality for vfork():
        - The child has its own memory heap; memory allocation/deallocation
          is allowed and the heap will be removed when calling _exit() or will
          be used for the code started by the exec*() functions.
        - The child will have a copy of the file descriptors as specified by
          the POSIX standard for the fork() function. File I/O is possible in
          the child, as is file manipulation with dup() etc.

        Difference with fork():
        - The virtual memory heap is not duplicated as in POSIX but the memory
          is shared between parent and child. AROS lives in one big single
          memory region so changes to memory in the child are also seen by the
          parent.

        Behavior for other resources not described in this doc may not be
        relied on for future compatibility.

    INPUTS
        -

    RESULT
        -1: error, no child is started; errno will be set.
        0: Running in child
        >0: Running in parent, pid of child is return value.

    NOTES
        The current launcher requires a DOS Process parent with an ETask.
        Direct vfork calls from a raw Exec Task are not yet admitted: DOS
        streams and pr_CES below require Process state. Retained worker
        context support alone does not establish that admission contract.

        Current implementation of vfork() will only really start running things
        in parallel on an exec*() call. After vfork(), child code will run until
        _exit() or exec*(). With _exit(), the child will exit and the parent
        will continue; with exec*(), the child will be detached and the parent
        will continue.

    EXAMPLE

    BUGS

    SEE ALSO
        execl(), execve(), execlp(), execv(), execvp()

    INTERNALS

******************************************************************************/

/* The following functions are used to update the child's and parent's privdata
   for the parent pretending to be running as child and for the child to take
   over. It is called in the following sequence:
   parent_enterpretendchild() is called in vfork() so the parent pretends to be
   running as child; child_takeover() is called by child if exec*() so it can
   continue from the parent state; parent_leavepretendchild() is called by
   parent to switch back to be running as parent
*/
static void parent_enterpretendchild(struct vfork_data *udata);
static void child_takeover(struct vfork_data *udata);
static void parent_leavepretendchild(struct vfork_data *udata);
static void parent_createchild(struct vfork_data *udata);

static __attribute__((noinline)) void __vfork_exit_controlled_stack(struct vfork_data *udata);

LONG launcher()
{
    D(bug("launcher: Entered child launcher, ThisTask=%p\n", FindTask(NULL)));

    struct Task *this = FindTask(NULL);
    struct vfork_data *udata = this->tc_UserData;
    BYTE child_signal;
    struct PosixCIntBase *PosixCBase = NULL;
    jmp_buf exec_exitjmp; /* jmp_buf for when calling __exec_do */
    /* Written by the exec'd program's exit through a longjmp() back into
       this function: without volatile its value after the jump is
       indeterminate (C11 7.13.2.1), and waitpid() got garbage or 0. */
    volatile int exec_error = 0;
    LONG ret = 0;

    /* A failed launcher may disappear before CreateNewProc returns. Publish
       its stable identity while this Task is live, before any failure path. */
    udata->child_pid = GetETaskID(this);

    /* Allocate signal for parent->child communication */
    child_signal = udata->child_signal = AllocSignal(-1);
    D(bug("launcher: Allocated child signal: %d\n", udata->child_signal));
    if (udata->child_signal == -1)
    {
        /* Lie */
        udata->child_errno = ENOMEM;
        SETCHILDSTATE(CHILD_STATE_SETUP_FAILED);
        Signal(udata->parent, 1UL << udata->parent_signal);
        return -1;
    }

    /* TODO: Can we avoid opening posixc.library for child process? */
    PosixCBase = (struct PosixCIntBase *)OpenLibrary((STRPTR) "posixc.library", 0);
    if (PosixCBase)
    {
        PosixCBase->PosixCBase.StdCBase = (struct StdCBase *)OpenLibrary((STRPTR) "stdc.library", 0);
        /* posixc_startup wires StdCIOBase for regularly-started programs; this
           launcher Task has no such startup, and __exec_prepare reaches it via
           __posixc_get_environptr (which crashed on a NULL StdCIOBase). */
        PosixCBase->PosixCBase.StdCIOBase = (struct StdCIOBase *)OpenLibrary((STRPTR) "stdcio.library", 0);
        if (!PosixCBase->PosixCBase.StdCBase || !PosixCBase->PosixCBase.StdCIOBase)
        {
            if (PosixCBase->PosixCBase.StdCIOBase)
                CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
            if (PosixCBase->PosixCBase.StdCBase)
                CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
            CloseLibrary((struct Library *)PosixCBase);
            PosixCBase = NULL;
        }
        else
            /* Our bases share the parent's pool (see __posixc_publish_stdbases);
               a program exec'd here must get a pool of its own. */
            __posixc_inherit_mempool(PosixCBase->PosixCBase.StdCBase, 0);
    }
    if (!PosixCBase)
    {
        D(bug("launcher:Failed to open libraries!\n"));
        FreeSignal(child_signal);
        udata->child_errno = ENOMEM;
        SETCHILDSTATE(CHILD_STATE_SETUP_FAILED);
        Signal(udata->parent, 1UL << udata->parent_signal);
        return -1;
    }
    D(bug("launcher: Opened PosixCBase: %x, StdCBase: %x\n",
          PosixCBase, PosixCBase->PosixCBase.StdCBase
    ));

    /* Capture while running in the actual child. Publish only retained heap
       objects; the proxy must never resolve its table through a child base. */
    udata->child_namespace = __fd_namespace_capture();
    udata->child_context = __cwd_runtime_context_capture();
    if (!udata->child_namespace || !udata->child_context) {
        __fd_namespace_drop(udata->child_namespace);
        __cwd_context_release(udata->child_context);
        udata->child_namespace = NULL;
        udata->child_context = NULL;
        CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
        CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
        CloseLibrary((struct Library *)PosixCBase);
        FreeSignal(child_signal);
        udata->child_errno = ENOMEM;
        SETCHILDSTATE(CHILD_STATE_SETUP_FAILED);
        Signal(udata->parent, 1UL << udata->parent_signal);
        return -1;
    }
    __cwd_runtime_conversion_set(udata->child_unix_paths);
    udata->child_posixcbase = PosixCBase;

    if (setjmp(exec_exitjmp) == 0)
    {
        /* Setup complete, signal parent */
        D(bug("launcher: Signaling parent that we finished setup\n"));
        SETCHILDSTATE(CHILD_STATE_SETUP_FINISHED);
        Signal(udata->parent, 1UL << udata->parent_signal);

child_wait_command:
        D(bug("launcher: Child waiting for exec or exit\n"));
        Wait(1UL << udata->child_signal);
        ASSERTPARENTSTATE(PARENT_STATE_EXEC_CALLED | PARENT_STATE_EXIT_CALLED);
        PRINTSTATE;

        if (udata->child_executed)
        {
            APTR exec_id;

            child_takeover(udata);

            /* Filenames passed from parent obey parent's doupath */

            PosixCBase->doupath = udata->parent_posixcbase->doupath;
            D(bug("launcher: doupath == %d for __exec_prepare()\n", PosixCBase->doupath));

            exec_id = udata->exec_id = __exec_prepare(
                udata->exec_filename,
                0,
                udata->exec_argv,
                udata->exec_envp
            );

            /* Reset handling of upath */
            PosixCBase->doupath = 0;
            udata->child_errno = errno;

            D(bug("launcher: informing parent that we have run __exec_prepare\n"));
            /* Inform parent that we have run __exec_prepare */
            SETCHILDSTATE(CHILD_STATE_EXEC_PREPARE_FINISHED);
            Signal(udata->parent, 1UL << udata->parent_signal);

            /* Wait 'till __exec_do() is called on parent process */
            D(bug("launcher: Waiting parent to get the result\n"));
            Wait(1UL << udata->child_signal);
            ASSERTPARENTSTATE(PARENT_STATE_EXEC_DO_FINISHED);
            PRINTSTATE;

            if (!exec_id) {
                /* Failed exec leaves the pretend child alive. Complete the
                   failure acknowledgement before the caller may retry: two
                   commands on one signal bit must never coalesce. */
                SETCHILDSTATE(CHILD_STATE_EXEC_FAILED_READY);
                Signal(udata->parent, 1UL << udata->parent_signal);
                goto child_wait_command;
            }

            D(bug("launcher: informing parent that we won't use udata anymore\n"));
            /* Inform parent that we won't use udata anymore */
            SETCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
            Signal(udata->parent, 1UL << udata->parent_signal);

            D(bug("launcher: waiting for parent to be after _exit()\n"));
            /* UDATA_NOT_USED transfers ownership back to the parent: from
               this point on, only child-local state may be accessed. */
            Wait(1UL << child_signal);

            if (exec_id)
            {
                D(bug("launcher: catch _exit()\n"));
                __stdc_program_startup(exec_exitjmp, (int *)&exec_error);

D(bug("launcher: executing command\n"));
                __exec_do(exec_id);

                assert(0); /* Should not be reached */
            }
            else
            {
                D(bug("launcher: __exec_prepare returned with an error\n"));
                ret = -1;
            }
        }
        else /* !udata->child_executed */
        {
            ret = udata->child_error;
            D(bug("launcher: child not executed\n"));

            D(bug("launcher: informing parent that we won't use udata anymore\n"));
            /* Inform parent that we won't use udata anymore */
            SETCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
            Signal(udata->parent, 1UL << udata->parent_signal);
            /* Even an _exit without exec must keep the borrowed StdC and
               path buffer alive until the proxy has restored its own base. */
            Wait(1UL << child_signal);
        }
    }
    else
    {
        /* child exited */
        D(bug("launcher: catched _exit(), errno=%d\n", exec_error));
        /* Return the exec'd program's status to the parent. */
        ret = exec_error;
    }

    /* DOS calls the entry's return value an exit code but does not publish it
       to ETask unless an exit hook does so. waitpid consumes this exact field.
       Publish from the real child, before its bases and context are closed. */
    {
        struct ETask *etask = GetETask(FindTask(NULL));
        if (etask) etask->et_Result1 = ret;
    }

    D(bug("launcher: freeing child_signal\n"));
    FreeSignal(child_signal);

    D(bug("launcher: closing libraries\n"));
    /* The launcher's streams are the parent's (NP_Input/Output/Error above):
       borrowed, and possibly closed by now. Closing the bases below may also
       drop the last reference to them, and the stdcio close hook writes its
       saved buffering mode into the handle that is still pr_CIS or pr_COS.
       Let go of them first, as posix_spawn()'s launcher does. */
    {
        struct Process *me = (struct Process *)FindTask(NULL);

        me->pr_CIS = BNULL;
        me->pr_COS = BNULL;
        me->pr_CES = BNULL;
    }
    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
    CloseLibrary((struct Library *)PosixCBase);
    
    D(bug("Child Done\n"));

    return ret;
}

/* This can be good for debugging */
#ifdef __arm__
#define SP 8
#define ALT 27
#endif

#ifndef SP
#define SP  _JMPLEN - 1
#define ALT _JMPLEN - 1
#endif

pid_t __vfork(jmp_buf env)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    struct Task *this = FindTask(NULL);
    if (this->tc_Node.ln_Type != NT_PROCESS || !GetETaskID(this))
    {
        errno = ENOSYS;
        vfork_longjmp(env, -1);
    }
    struct vfork_data *udata = AllocMem(sizeof(struct vfork_data), MEMF_ANY | MEMF_CLEAR);
    if (udata == NULL)
    {
        errno = ENOMEM;
        vfork_longjmp(env, -1);
    }
    D(bug("__vfork: Parent: allocated udata %p, jmp_buf %p\n", udata, udata->vfork_jmp));
    _VFORK_COPYENV(udata->vfork_jmp,env);

    D(bug("__vfork: Parent: initial jmp_buf %p\n", env));
    D(bug("__vfork: Parent: ip: %p, stack: %p, alt: 0x%p\n", env->retaddr, env->regs[SP], env->regs[ALT]));
    D(bug("__vfork: Parent: Current altstack 0x%p\n", *((void **) this->tc_SPLower)));
    D(hexdump(env, 0, sizeof(jmp_buf) + sizeof(void *) * 4));

    udata->parent = this;
    udata->prev = PosixCBase->vfork_data;

    D(bug("__vfork: Parent: Saved old parent's vfork_data: %p\n", udata->prev));
    udata->parent_posixcbase = PosixCBase;

    parent_createchild(udata);

    D(bug("__vfork: Parent: Setting jmp_buf at %p\n", udata->parent_newexitjmp));
    if (setjmp(udata->parent_newexitjmp) == 0)
    {
        udata->parent_olderrorptr = __stdc_set_errorptr(&udata->child_error);
        /* A pthread opens stdc without program startup. It has a valid
           jmp_buf storage area, but no program-result pointer to inherit. */
        udata->child_error = udata->parent_olderrorptr
            ? *udata->parent_olderrorptr : 0;
        __stdc_set_exitjmp(udata->parent_newexitjmp, udata->parent_oldexitjmp);

        parent_enterpretendchild(udata);

        D(bug("__vfork: ParentPretendingChild(%p) jumping to jmp_buf %p\n",
              udata->parent, &udata->vfork_jmp
        ));
        D(bug("__vfork: ip: %p, stack: %p alt: %p\n",
              udata->vfork_jmp[0].retaddr, udata->vfork_jmp[0].regs[SP],
              udata->vfork_jmp[0].regs[ALT]
        ));

        vfork_longjmp(udata->vfork_jmp, 0);
        assert(0); /* not reached */
        return (pid_t) 0;
    }
    else /* setjmp() != 0; _exit() was called */
    {
        D(bug("__vfork: ParentPretendingChild: exiting or executed\n"));

        /* Stack may have been overwritten when we return here,
         * we jump to here from a function lower in the call chain
         */
        PosixCBase = __cwd_runtime_base();
        udata = PosixCBase->vfork_data;

        D(bug("__vfork: ParentPretendingChild: vfork_data = %x\n", udata));

        if (!udata->child_executed)
        {
            D(bug("__vfork: ParentPretendingChild: not executed\n"));

            D(bug("__vfork: ParentPretendingChild: Signaling child %p, signal %d\n", udata->child, udata->child_signal));
            SETPARENTSTATE(PARENT_STATE_EXIT_CALLED);
            Signal(udata->child, 1UL << udata->child_signal);
        }

        D(bug("__vfork: ParentPretendingChild: Waiting for child to finish using udata, me=%p, signal %d\n", FindTask(NULL),
                udata->parent_signal));
        /* Wait for child to finish using udata */
        Wait(1UL << udata->parent_signal);
        ASSERTCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
        PRINTSTATE;

        D(bug("__vfork: ParentPretendingChild: fflushing\n"));
        fflush(NULL);

        __vfork_exit_controlled_stack(udata);

        assert(0); /* not reached */
        return (pid_t) 1;
    }
}

/*
 * The sole purpose of this function is to enable control over allocation of dummy and env.
 * Previously they were allocated in the ending code of __vfork function. On ARM however
 * this was causing immediate allocation of space at entry to the __vfork function. Moreover
 * the jmp_buf is aligned(16) and as such is represented on the stack as a pointer to stack
 * region instead of offset from stack base.
 *
 * The exit block of __vfork function represents code that underwent a number of longjumps. The
 * stack there is not guaranteed to be preserved, thus the on-stack pointer representing dummy
 * and env were also damaged. Extracting the code below allows to control when the variables
 * are allocated (as long as the function remains not inlined).
 */
static __attribute__((noinline)) void __vfork_exit_controlled_stack(struct vfork_data *udata)
{
    jmp_buf dummy;
    jmp_buf env;
    pid_t child_pid = udata->child_pid;

    D(bug("__vfork: ParentPretendingChild: freeing parent signal\n"));
    FreeSignal(udata->parent_signal);

    errno = udata->child_errno;

    /* leavepretendchild will restore old StdCBase and thus also
       old startup jmp_buf.
       This is also the reason this function has to be called before
       signaling child that we are after _exit().
    */
    parent_leavepretendchild(udata);

    /* Both launcher paths wait for this final acknowledgement. */
    SETPARENTSTATE(PARENT_STATE_STOPPED_PRETENDING);
    Signal(udata->child, 1UL << udata->child_signal);
    __fd_namespace_drop(udata->child_namespace);
    __cwd_context_release(udata->child_context);

    D(bug("__vfork: Parent: restoring startup buffer\n"));
    /* Restore parent errorptr and startup buffer */
    __stdc_set_errorptr(udata->parent_olderrorptr);
    __stdc_set_exitjmp(udata->parent_oldexitjmp, dummy);

    /* Save some data from udata before udata is being freed */
    _VFORK_COPYENV(env,udata->vfork_jmp);

    D(bug("__vfork: Parent: freeing udata\n"));
    FreeMem(udata, sizeof(struct vfork_data));

    D(bug("__vfork: Parent jumping to jmp_buf %p\n", env));
    D(bug("__vfork: ip: %p, stack: %p\n", env->retaddr, env->regs[SP]));
    vfork_longjmp(env, child_pid);
}

static void parent_createchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    jmp_buf vfork_jmp;
    struct Task *self = FindTask(NULL);
    struct Process *parent = (struct Process *)self;
    struct __cwd_snapshot paths;
    BPTR child_cwd, child_home;

    /* Inherit the parent's stack size for the child process.  An exec*()ed
     * child runs via RunCommand() using the child CLI's cli_DefaultStack,
     * which DOS derives from the child process's pr_StackSize (newcliproc.c).
     * Without NP_StackSize the child gets AROS's small default stack, so a
     * stack-hungry exec'd program (e.g. a git subprocess) overflows it even
     * though the parent was given a large stack.  Unix exec preserves the
     * stack, so inherit the parent's here. */
    IPTR childstack = (IPTR)self->tc_SPUpper - (IPTR)self->tc_SPLower;

    _VFORK_COPYENV(vfork_jmp,udata->vfork_jmp);

    /* Logical paths can differ from Process fields (including on workers).
       Duplicate while the snapshot owns the source locks. Explicit NP locks
       transfer to the child only on successful CreateNewProc. */
    if (!__cwd_runtime_snapshot(&paths)) {
        FreeMem(udata, sizeof(*udata));
        errno = ENOMEM;
        vfork_longjmp(vfork_jmp, -1);
    }
    udata->child_unix_paths = paths.unix_paths;
    child_cwd = DupLock(__cwd_directory_lock(paths.cwd));
    child_home = DupLock(__cwd_directory_lock(paths.progdir));
    __cwd_snapshot_release(&paths);
    if (!child_cwd || !child_home) {
        UnLock(child_cwd);
        UnLock(child_home);
        FreeMem(udata, sizeof(*udata));
        errno = ENOMEM;
        vfork_longjmp(vfork_jmp, -1);
    }

    struct TagItem tags[] =
    {
        { NP_Entry,         (IPTR) launcher },
        { NP_StackSize,     (IPTR) childstack },
        { NP_CloseInput,    (IPTR) FALSE },
        { NP_CloseOutput,   (IPTR) FALSE },
        { NP_CloseError,    (IPTR) FALSE },
        /* The launcher opens a fresh posixc.library instance before the
           pretend-child descriptor table is installed; its OpenLib stdio hook
           needs valid DOS streams on the new Process itself.  CreateNewProc
           does not infer them for this custom NP_Entry launcher. */
        { NP_Input,         (IPTR) Input() },
        { NP_Output,        (IPTR) Output() },
        { NP_Error,         (IPTR) parent->pr_CES },
        { NP_Cli,           (IPTR) TRUE },
        { NP_CurrentDir,    (IPTR) child_cwd },
        { NP_HomeDir,       (IPTR) child_home },
        { NP_Name,          (IPTR) "vfork()" },
        { NP_UserData,      (IPTR) udata },
        { NP_NotifyOnDeath, (IPTR) TRUE },
        { TAG_DONE, 0 }
    };

    D(bug("__vfork: Parent: Allocating parent signal\n"));
    /* Allocate signal for child->parent communication */
    udata->parent_signal = AllocSignal(-1);
    if (udata->parent_signal == -1)
    {
        /* Couldn't allocate the signal, return -1 */
        UnLock(child_cwd);
        UnLock(child_home);
        FreeMem(udata, sizeof(struct vfork_data));
        errno = ENOMEM;
        vfork_longjmp(vfork_jmp, -1);
    }

    int old_flags = PosixCBase->flags;
    PosixCBase->flags |= VFORK_PARENT;

    D(bug("__vfork: Parent: Creating child\n"));
    udata->child = (struct Task*) CreateNewProc(tags);

    if (udata->child == NULL)
    {
        D(bug("__vfork: Child could not be created\n"));
        /* Something went wrong, return -1 */
        UnLock(child_cwd);
        UnLock(child_home);
        PosixCBase->flags = old_flags;
        FreeSignal(udata->parent_signal);
        FreeMem(udata, sizeof(struct vfork_data));
        errno = ENOMEM; /* Most likely */
        vfork_longjmp(vfork_jmp, -1);
    }
    D(bug("__vfork: Parent: Child created %p, waiting to finish setup\n", udata->child));

    /* Wait for child to finish setup */
    Wait(1UL << udata->parent_signal);
    ASSERTCHILDSTATE(CHILD_STATE_SETUP_FAILED | CHILD_STATE_SETUP_FINISHED);
    PRINTSTATE;

    PosixCBase->flags = old_flags;
    if (udata->child_errno)
    {
        /* An error occured during child setup */
        D(bug("__vfork: Child returned an error (%d)\n", udata->child_errno));
        int error = udata->child_errno;
        ChildWait(udata->child_pid);
        ChildFree(udata->child_pid);
        FreeSignal(udata->parent_signal);
        FreeMem(udata, sizeof(*udata));
        errno = error;
        vfork_longjmp(vfork_jmp, -1);
    }

    if (!__vfork_binding_enter(PosixCBase, udata->child_namespace,
                              udata->child_context, &udata->binding)) {
        /* Refuse before changing StdC/exitjmp or running any user child code.
           Let the actual launcher finish its normal exit handshake. */
        SETPARENTSTATE(PARENT_STATE_EXIT_CALLED);
        Signal(udata->child, 1UL << udata->child_signal);
        Wait(1UL << udata->parent_signal);
        SETPARENTSTATE(PARENT_STATE_STOPPED_PRETENDING);
        Signal(udata->child, 1UL << udata->child_signal);
        /* The final acknowledgement permits teardown; join the exact child
           before discarding the failed operation's death notification. */
        ChildWait(udata->child_pid);
        ChildFree(udata->child_pid);
        __fd_namespace_drop(udata->child_namespace);
        __cwd_context_release(udata->child_context);
        FreeSignal(udata->parent_signal);
        FreeMem(udata, sizeof(*udata));
        errno = ENOMEM;
        vfork_longjmp(vfork_jmp, -1);
    }
}

static void parent_enterpretendchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    D(bug("parent_enterpretendchild(%x): entered\n", udata));

    PosixCBase->vfork_data = udata;

    /* Remember and switch StdCBase */
    udata->parent_stdcbase = PosixCBase->PosixCBase.StdCBase;
    PosixCBase->PosixCBase.StdCBase = udata->child_posixcbase->PosixCBase.StdCBase;
    /* _[eE]xit() can also be called with the switched StdCBase so we also
       register the exit jmp_buf in this StdCBase. We don't need to remember
       old as child will overwrite these if it should call __exec_do().
    */
    __stdc_program_startup(udata->parent_newexitjmp, &udata->child_error);

#if (0)
    /* Remember and switch env var list */
    udata->parent_env_list = __posixc_get_envlistptr();
    __posixc_set_envlistptr(udata->child_posixcbase->PosixCBase.StdCIOBase->env_list);
#endif

    /* The retained table/context scope was admitted before any startup state
       was changed. Worker bases still own the original namespace. */

    /* Remember and switch chdir fields */
    udata->parent_cd_changed = PosixCBase->cd_changed;
    PosixCBase->cd_changed = udata->child_posixcbase->cd_changed;
    udata->parent_cd_lock = PosixCBase->cd_lock;
    PosixCBase->cd_lock = udata->child_posixcbase->cd_lock;
    udata->parent_curdir = CurrentDir(((struct Process *)udata->child)->pr_CurrentDir);

    /* Remember and switch upathbuf */
    udata->parent_upathbuf = PosixCBase->upathbuf;
    udata->parent_upath_size = PosixCBase->upath_size;
    /* The launcher owns its buffer. Use separate scratch space here. */
    PosixCBase->upathbuf = NULL;
    PosixCBase->upath_size = 0;

    /* Pretend to be running as the child created by vfork */
    udata->parent_flags = PosixCBase->flags;
    PosixCBase->flags |= PRETEND_CHILD;

    D(bug("parent_enterpretendchild: leaving\n"));
}

static void child_takeover(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    D(bug("child_takeover(%x): entered\n", udata));

    /* Set current dir to parent's current dir */
    PosixCBase->cd_changed = udata->parent_posixcbase->cd_changed;
    PosixCBase->cd_lock = udata->parent_posixcbase->cd_lock;
    CurrentDir(((struct Process *)udata->parent)->pr_CurrentDir);

    D(bug("child_takeover(): leaving\n"));
}

static void parent_leavepretendchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    D(bug("parent_leavepretendchild(%x): entered\n", udata));

    /* Refusal indicates a violated same-Task/LIFO runtime contract. Do not
       free the scope or resume the parent with a partial restoration. */
    if (!__vfork_binding_leave(PosixCBase, &udata->binding)) {
        Alert(AT_DeadEnd);
        for (;;) Wait(0);
    }

    /* Restore parent's StdCBase */
    PosixCBase->PosixCBase.StdCBase = udata->parent_stdcbase;

#if (0)
    /* Restore parent's env var list */
    __posixc_set_envlistptr(udata->parent_env_list);
#endif

    /* Switch to currentdir from before vfork() call */
    PosixCBase->cd_changed = udata->parent_cd_changed;
    PosixCBase->cd_lock = udata->parent_cd_lock;
    CurrentDir(udata->parent_curdir);

    /* Restore parent's upathbuf */
    FreeVec(PosixCBase->upathbuf);
    PosixCBase->upathbuf = udata->parent_upathbuf;
    PosixCBase->upath_size = udata->parent_upath_size;

    /* Switch to previous vfork_data */
    PosixCBase->vfork_data = udata->prev;
    PosixCBase->flags = udata->parent_flags;

    D(bug("parent_leavepretendchild: leaving\n"));
}
