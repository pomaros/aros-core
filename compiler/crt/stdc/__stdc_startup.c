/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Copyright (C) 2009-2020, The AROS Development Team. All rights reserved.
*/
#include <dos/dos.h>
#include <dos/stdio.h>
#include <exec/alerts.h>
#include <proto/exec.h>

#include <assert.h>
#include <errno.h>
#include <setjmp.h>

#include <aros/debug.h>

#include "__stdc_intbase.h"
#include "__exitfunc.h"
#include "debug.h"
#include "__sigprovider.h"

/*****************************************************************************

    NAME */
        void __stdc_program_startup(

/*  SYNOPSIS */
        jmp_buf exitjmp,
        int *errorptr)

/*  FUNCTION
        This is called during program startup and before calling main.
        This is to allow stdc.library to do some initialization that couldn't
        be done when opening the library.

    INPUTS
        exitjmp - jmp_buf to jump to to exit the program
        errorptr - pointer to store return value of program

    RESULT
        -

    NOTES
        This function is normally called by the startup code so one
        should not need to do it oneself.

        TODO: Maybe this function should be implemented using Tags so that
        functionality can be extended in the future without breaking backwards
        compatibility.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();

    D(bug("[%s] %s: StdCBase 0x%p\n", STDCNAME, __func__, StdCBase));

    StdCBase->startup_errorptr = errorptr;
    *StdCBase->exit_jmpbuf = *exitjmp;
    errno = 0; /* Reset at program entry, never on an additional library open. */
    StdCBase->startup_task = FindTask(NULL);

    /* The program starts in its process, if the task has one */
    {
        const struct CRTSignalProvider *provider;
        APTR process = __stdc_sigprocess(&provider);

        if (process && provider->sp_Version >= 4)
            provider->sp_ProgramStart(process);
    }
}

/*****************************************************************************

    NAME */
        void __stdc_program_end(

/*  SYNOPSIS */
        void)

/*  FUNCTION
        This function is to be called when main() has returned or after
        program has exited. This allows to stdc.library to do some
        cleanup that can't be done during closing of the library.

    INPUTS
        -

    RESULT
        -

    NOTES
        This function is normally called by the startup code so one
        should not need to do it oneself.

        TODO: Maybe this function should be implemented using Tags so that
        functionality can be extended in the future without breaking backwards
        compatibility.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS


******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();
    D(bug("[%s] %s()\n", STDCNAME, __func__));

    /* A POSIX signal still pending is delivered before the program ends
       (aros/crt_signals.h, sp_Deliver): one whose default action ends the
       process enters this function again, as an abnormal exit. */
    {
        const struct CRTSignalProvider *provider;
        APTR process = __stdc_sigprocess(&provider);

        if (process && provider->sp_Version >= 2)
            provider->sp_Deliver(process);
    }

    struct ETask *etask = GetETask(FindTask(NULL));
    if (etask)
        etask->et_Result1 = *StdCBase->startup_errorptr;

    if (!(StdCBase->flags & ABNORMAL_EXIT))
        __callexitfuncs();

    /* The program is over: the other threads of its process stop. */
    {
        const struct CRTSignalProvider *provider;
        APTR process = __stdc_sigprocess(&provider);

        if (process)
            provider->sp_ProgramEnd(process);
    }
}

/*****************************************************************************

    NAME */
        int *__stdc_set_errorptr(

/*  SYNOPSIS */
        int *errorptr)

/*  FUNCTION
        This function sets the pointer to store error return value for
        program exit.

    INPUTS
        errorptr - new pointer to return value

    RESULT
        old pointer to return value

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();
    int *old = StdCBase->startup_errorptr;

    StdCBase->startup_errorptr = errorptr;

    return old;
}

/*****************************************************************************

    NAME */
        int *__stdc_get_errorptr(

/*  SYNOPSIS */
        void)

/*  FUNCTION
        This function gets the pointer to store error return value for
        program exit.

    INPUTS
        -

    RESULT
        pointer to return value

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();
    return StdCBase->startup_errorptr;
}

/*****************************************************************************

    NAME */
         void __stdc_set_exitjmp(

/*  SYNOPSIS */
        jmp_buf exitjmp,
        jmp_buf previousjmp)

/*  FUNCTION
        This function set the jmp_buf to use for directly exiting current
        program.

    INPUTS
        exitjmp - new jmp_buf for exiting

    RESULT
        previous jmp_buf for exiting

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();
   
    *previousjmp = *StdCBase->exit_jmpbuf;
    *StdCBase->exit_jmpbuf = *exitjmp;
    StdCBase->startup_task = FindTask(NULL);
}

/*****************************************************************************

    NAME */
        void __stdc_jmp2exit(

/*  SYNOPSIS */
        int normal,
        int retcode)

/*  FUNCTION
        This function directly jumps to the exit of a program.

    INPUTS
        normal - Indicates if exit is normal or not. When it is abnormal no
                 atexit functions will be called.
        retcode - the return code for the program.

    RESULT
        -

    NOTES
        In normal operation this function does not return.
        If this function returns it means that this function was called in a
        context where jmp_buf for exit was not initialized. Likely cause is
        a module that opened stdc.library.
        Be sure to capture this situation.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();

    /* No __stdc_program_startup() called; Alert()
    */
    if (StdCBase->startup_errorptr == NULL)
    {
        kprintf("[%s] %s: Trying to exit without proper initialization\n", STDCNAME, __func__);
        Alert(AT_DeadEnd | AG_BadParm);
    }

    /* exit_jmpbuf points into the stack of the task that started the
       program. Another task sharing this base (a pthread calling exit() or
       abort()) must not jump there: it would run the exit code on a stack
       that task is still using. Ask the program's task to stop and park
       this one: a threading library ends it through the function it gave
       __stdc_set_taskexit(), otherwise it is parked for good. */
    if (StdCBase->startup_task && FindTask(NULL) != StdCBase->startup_task)
    {
        const struct CRTSignalProvider *provider;
        APTR process = __stdc_sigprocess(&provider);

        if (process)
        {
            /* The process ends through the program's task, which runs the
               exit functions (normal) on its own stack. This thread ends
               as every other one of the process does. */
            provider->sp_Exit(process, normal, retcode);
            if (provider->sp_Version >= 2)
                provider->sp_Deliver(process);
        }
        else
        {
            struct Task *me = FindTask(NULL);

            kprintf("[%s] %s(%d) called by task '%s', not the program's task '%s': signalling that to break\n",
                STDCNAME, normal ? "exit" : "abort", retcode,
                me->tc_Node.ln_Name ? me->tc_Node.ln_Name : "",
                StdCBase->startup_task->tc_Node.ln_Name ? StdCBase->startup_task->tc_Node.ln_Name : "");
            Signal(StdCBase->startup_task, SIGBREAKF_CTRL_C);
        }
        if (StdCBase->taskexit)
            StdCBase->taskexit(retcode);
        for (;;)
            Wait(0);
    }

    if (!normal)
        StdCBase->flags |= ABNORMAL_EXIT;

    *StdCBase->startup_errorptr = retcode;

    longjmp(StdCBase->exit_jmpbuf, 1);

    assert(0); /* Not reached */
}

/*****************************************************************************

    NAME */
        void __stdc_set_taskexit(

/*  SYNOPSIS */
        void (*taskexit)(int returncode))

/*  FUNCTION
        Set how exit(), abort() and an unhandled signal end a task that shares
        the program's stdc.library base but is not the task that started the
        program, such as a thread.

    INPUTS
        taskexit - Called with the exit code in such a task; it ends the
                   task. NULL, or a function that returns, leaves such a
                   task waiting forever.

    RESULT
        -

    NOTES
        This function is private and meant for threading libraries; the
        pthread link library sets a function that calls pthread_exit().

        In a program that uses posixc.library, a thread that calls this
        sets how it ends itself, and nothing else. A threading library
        calls it in each thread it starts: a shared library linked with a
        threading library of its own then changes nothing for the
        program's threads, nor the program for those of the library. The
        program's task sets it for the threads that did not.

        exit() cannot run the program's exit code in such a task: that code
        has to run on the stack of the program's task. Before taskexit is
        called the program's task is sent SIGBREAKF_CTRL_C.

    EXAMPLE

    BUGS

    SEE ALSO
        exit(), abort()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase =
        (struct StdCIntBase *)__aros_getbase_StdCBase();

    const struct CRTSignalProvider *provider;
    APTR process = __stdc_sigprocess(&provider);

    /* The process's threads end the same way when a signal ends it. */
    if (process)
        provider->sp_SetThreadExit(process, taskexit);
    /* the base is shared: with a process, a thread leaves it alone */
    if (!process || !StdCBase->startup_task || FindTask(NULL) == StdCBase->startup_task)
        StdCBase->taskexit = taskexit;
}
