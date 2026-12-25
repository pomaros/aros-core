/*
  Copyright (C) 2014 Szilard Biro
  Copyright (C) 2018 Harry Sintonen
  Copyright (C) 2019 Stefan "Bebbo" Franke - AmigaOS 3 port

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

/* Altered (2026 John KNIPPER): a static condition is set up once through Exec. */
#include "pthread_intern.h"
#include "debug.h"

// Make a condition usable that its first users find as PTHREAD_COND_INITIALIZER
// or zero-filled memory left it; any number of them may arrive at once, in
// any copy of this library. Exec initialises the semaphore exactly once. The
// waiter list and the clock are then set up under that semaphore, and the
// mark that lets a caller pass is stored after them: nobody adds a waiter to
// a list that is still to be cleared, or reads the clock before it is set.
// Zero-filled memory names CLOCK_MONOTONIC, so the clock is stored here.
int _pthread_cond_ensure_init(pthread_cond_t *cond)
{
    struct SignalSemaphore *sem = &cond->semaphore;
    struct Node *mark;

    if (_pthread_cond_ready(cond))
        return 0;

    if (!InitSemaphoreOnce(sem, _pthread_sem_state(sem), 0))
        return EINVAL;

    ObtainSemaphore(sem);
    mark = __atomic_load_n(&sem->ss_Link.ln_Succ, __ATOMIC_ACQUIRE);
    if (mark == NULL)
    {
#ifdef CLOCK_REALTIME
        cond->cond_clock = CLOCK_REALTIME;
#else
        cond->cond_clock = 0;
#endif
        NEWLIST((struct List *)&cond->waiters);
        mark = PTHREAD_COND_READY;
        __atomic_store_n(&sem->ss_Link.ln_Succ, mark, __ATOMIC_RELEASE);
    }
    ReleaseSemaphore(sem);

    // anything else was never a static initializer
    return mark == PTHREAD_COND_READY ? 0 : EINVAL;
}

/****************************************************************************
    NAME */
        int pthread_cond_init(

/*  SYNOPSIS */
        pthread_cond_t *cond,
        const pthread_condattr_t *attr)

/*  FUNCTION
        Initialize a condition variable with an empty waiter list. Select the
        absolute-deadline clock from attr, or CLOCK_REALTIME by default.

    INPUTS
        cond - Non-NULL writable condition storage, not already in use.
        attr - Attributes initialized with pthread_condattr_init(), or NULL.
            On AROS, CLOCK_REALTIME and CLOCK_MONOTONIC are accepted.

    RESULT
        0 on success. EINVAL if cond is NULL or attr specifies an unsupported
        clock on AROS. Validation failure leaves cond unchanged.
        Errors are returned directly.

    NOTES
        Include <pthread.h>; link with pthread. No waiter or timer is allocated.
        The caller retains the storage until no task can wait or signal and
        pthread_cond_destroy() has completed. Attributes are copied and need
        not outlive the condition. Initialize before publishing to other tasks.
        Use pthread_condattr_init(), not manual zeroing: clock identifier 0
        denotes CLOCK_MONOTONIC on AROS, not the realtime default.

    BUGS
        Process-sharing attributes are ignored. Reinitialization of an active
        condition is not detected. Calling this while another task uses or
        initializes the same condition is invalid; only the first use of a
        statically initialized condition is serialized.

    SEE ALSO
        pthread_cond_wait(),
        pthread_cond_timedwait(),
        pthread_cond_destroy()

*****************************************************************************/
{
    D(bug("%s(%p, %p)\n", __FUNCTION__, cond, attr));

    if (cond == NULL)
        return EINVAL;

#ifdef CLOCK_REALTIME
    if (attr != NULL &&
        attr->cond_clock != CLOCK_REALTIME && attr->cond_clock != CLOCK_MONOTONIC)
        return EINVAL;
#endif

    InitSemaphore(&cond->semaphore);
    NEWLIST((struct List *)&cond->waiters);
#ifdef CLOCK_REALTIME
    /* The clock every absolute pthread_cond_timedwait() deadline on this
     * condvar is read against. NULL attr (and the static initializer, and
     * the first use of a static condition) means the POSIX realtime default. */
    cond->cond_clock = (attr != NULL) ? attr->cond_clock : CLOCK_REALTIME;
#else
    cond->cond_clock = (attr != NULL) ? attr->cond_clock : 0;
#endif
    // last: with these two marks the first use takes the condition as it is
    _pthread_sem_publish(&cond->semaphore);
    __atomic_store_n(&cond->semaphore.ss_Link.ln_Succ, PTHREAD_COND_READY, __ATOMIC_RELEASE);

    return 0;
}
