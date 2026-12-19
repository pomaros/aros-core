/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    POSIX.1-2008 function sigprocmask().
*/

#include "__posixc_intbase.h"

#include <aros/debug.h>
#include <aros/symbolsets.h>

#include LC_LIBDEFS_FILE

#include <string.h>
#include <errno.h>

/*****************************************************************************

    NAME */

#include <signal.h>

        int sigprocmask (

/*  SYNOPSIS */
        int  how,
        const  sigset_t *set,
        sigset_t *oldset)

/*  FUNCTION
        Examine or change the signal mask of the calling thread.

    INPUTS
        how    - how to change the mask: SIG_BLOCK, SIG_UNBLOCK, or
                 SIG_SETMASK
        set    - if non-NULL, the set of signals to apply according to 'how'
        oldset - if non-NULL, receives the previous signal mask

    RESULT
        0 on success, -1 on error with errno set.

    NOTES
        Since AROS does not deliver asynchronous signals the mask only
        affects what raise() would do if checked.

    EXAMPLE

    BUGS

    SEE ALSO
        sigaction(), raise()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase =
        __cwd_runtime_base();
    unsigned int i;

    if (!PosixCBase)
    {
        errno = EINVAL;
        return -1;
    }

    /* Return old mask if requested */
    if (oldset)
        memcpy(oldset, &PosixCBase->sigmask, sizeof(sigset_t));

    if (set)
    {
        switch (how)
        {
        case SIG_BLOCK:
            /* OR in the new set */
            for (i = 0; i < _SIG_WORDS; i++)
                PosixCBase->sigmask.__val[i] |= set->__val[i];
            break;

        case SIG_UNBLOCK:
            /* AND out the new set */
            for (i = 0; i < _SIG_WORDS; i++)
                PosixCBase->sigmask.__val[i] &= ~set->__val[i];
            break;

        case SIG_SETMASK:
            /* Replace entirely */
            memcpy(&PosixCBase->sigmask, set, sizeof(sigset_t));
            break;

        default:
            errno = EINVAL;
            return -1;
        }
    }

    return 0;
} /* sigprocmask */

/* The mask survives fork and exec in POSIX: children of vfork(), of
   posix_spawn() and the programs they run start with their parent's. */
static int __sigmask_init(struct PosixCIntBase *PosixCBase)
{
    struct PosixCIntBase *pPosixCBase = __GM_GetBaseParent(PosixCBase);

    if (pPosixCBase && (pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)))
        PosixCBase->sigmask = pPosixCBase->sigmask;
    else
        memset(&PosixCBase->sigmask, 0, sizeof(PosixCBase->sigmask));

    return 1;
}

ADD2OPENLIB(__sigmask_init, 0);
