/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.
*/
#ifndef __STDC_SIGPROVIDER_H
#define __STDC_SIGPROVIDER_H

#include <exec/types.h>

struct CRTSignalProvider;

/* The calling task's process in the published signal provider
   (aros/crt_signals.h), with the provider in *used; NULL when there is
   none or the task is not part of one of its processes. */
APTR __stdc_sigprocess(const struct CRTSignalProvider **used);

#include <aros/crt_signals.h>

#endif
