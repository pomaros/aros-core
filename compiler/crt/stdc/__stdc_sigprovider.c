/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The signal provider (aros/crt_signals.h): the POSIX runtime that owns
    processes, their threads and kill() takes over signal(), raise() and
    the exit of a thread for the tasks that belong to one of its processes.
*/

#include <proto/exec.h>
#include <aros/crt_signals.h>

#include "__sigprovider.h"

/* Found once: the registry is permanent. */
static struct CRTSignals *registry;

APTR __stdc_sigprocess(const struct CRTSignalProvider **used)
{
    struct CRTSignals *reg = __atomic_load_n(&registry, __ATOMIC_ACQUIRE);
    const struct CRTSignalProvider *p;
    APTR process = NULL;

    *used = NULL;
    if (!reg)
    {
        reg = CRTSignalsGet(FALSE);
        if (!reg)
            return NULL;
        __atomic_store_n(&registry, reg, __ATOMIC_RELEASE);
    }
    ObtainSemaphoreShared(&reg->cs_Sem);
    p = reg->cs_Provider;
    if (p)
        process = p->sp_Current();
    ReleaseSemaphore(&reg->cs_Sem);
    if (process)
        *used = p;
    return process;
}
