/*
    Copyright (C) 1995-2013, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <aros/debug.h>
#include <setjmp.h>

#include <dos/programend.h>
#include <proto/exec.h>

#include "dos_intern.h"

/*
 * On m68k exiting a program can be performed by setting SP
 * to (FindTask(NULL)->pr_ReturnAddr - 4), and performing an rts.
 *
 * For the complete code, see arch/m68k-amiga/dos/exit.c and
 * arch/m68k-amiga/dos/bcpl.S, "BCPL Exit"
 *
 * pr_ReturnAddr points to the actual stack size.
 *
 * Similar construction should work on all CPUs. I guess this is what
 * is used by Exit() routine.
 *
 * For other CPUs we don't keep exact stack layout and consider it
 * private. Only Exit() knows what to do with it. However we keep stack
 * size value where it was, some code relies on it.
 */
struct StackState
{
    IPTR stackSize;
    APTR stackLower;
    APTR stackUpper;
    ULONG retval;
    struct MinList endHooks;    /* AddProgramEndHook() */
    jmp_buf state;
};

struct MinList *__dos_program_end_hooks(struct Process *me)
{
    struct StackState *ss = me->pr_ReturnAddr;

    return ss ? &ss->endHooks : NULL;
}

/* The program is over: tell the libraries that asked. Its results stay as
   they are. A hook may add others, which are called too. */
static void program_over(struct StackState *ss, struct Process *me)
{
    struct ProgramEndHook *hook;
    SIPTR result2 = me->pr_Result2;

    me->pr_ReturnAddr = ss;
    while ((hook = (struct ProgramEndHook *)RemHead((struct List *)&ss->endHooks)) != NULL)
        hook->ph_Entry(hook->ph_Data);
    me->pr_Result2 = result2;
}

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH1(void, Exit,

/*  SYNOPSIS */
        AROS_LHA(LONG, returnCode, D1),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 24, Dos)

/*  FUNCTION
        Instantly terminate the program.

    INPUTS
        returnCode - Process' return code.

    RESULT
        None.

    NOTES
        Calling this function bypasses normal termination sequence of your program.
        Automatically opened libraries will not be closed, destructors will not be
        called, etc. Do this only if you really know what are you doing. It's not
        advised to use this function at all.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct Process *me = (struct Process *)FindTask(NULL);
    struct StackState *ss;

    ASSERT_VALID_PROCESS(me);
    ss = me->pr_ReturnAddr;

    /* Return code can be zero, so we can't pass it via longjmp() */
    ss->retval = returnCode;

    /* Close dos.library because the program has opened it in order to obtain DOSBase */
    CloseLibrary(&DOSBase->dl_lib);

    /* Disable() because we may have to swap stack limits */
    Disable();
    longjmp(ss->state, 1);

    AROS_LIBFUNC_EXIT
} /* Exit */

/*
 * CallEntry() is also defined here because it is closely associated with
 * Exit() implementation.
 * For different CPUs we may have optimized versions of these two functions in asm.
 */
ULONG CallEntry(STRPTR argptr, ULONG argsize, LONG_FUNC entry, struct Process *me)
{
    struct StackState ss;

    /* Set the first IPTR to something like on AmigaOS(tm) */
    ss.stackSize  = (APTR)&ss - me->pr_Task.tc_SPLower;
    /* Remember stack limits for Exit() */
    ss.stackLower = me->pr_Task.tc_SPLower;
    ss.stackUpper = me->pr_Task.tc_SPUpper;
    NEWLIST((struct List *)&ss.endHooks);
    me->pr_ReturnAddr = &ss;

    if (setjmp(ss.state))
    {
        /*
         * We came here from Exit().
         * Restore stack limits because the program might have swapped stack.
         * We are clever enough to recover from this.
         */
        me->pr_Task.tc_SPLower = ss.stackLower;
        me->pr_Task.tc_SPUpper = ss.stackUpper;

        Enable(); /* We Disable()d in Exit() */
    }
    else
        ss.retval = AROS_UFC3(ULONG, entry,
                         AROS_UFCA(STRPTR, argptr, A0),
                         AROS_UFCA(ULONG, argsize, D0),
                         AROS_UFCA(struct ExecBase *, SysBase, A6));

    program_over(&ss, me);
    return ss.retval;
}
