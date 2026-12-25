/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <stdlib.h>
#include "randomhold.h"

/* Keep the first opener's bindings for comparison after RunCommand(). */
static int remember_bases(struct RandomholdBase *base)
{
    base->posixc = __aros_getbase_PosixCBase();
    base->stdc = base->posixc->StdCBase;
    base->stdcio = base->posixc->StdCIOBase;
    return TRUE;
}

ADD2INITLIB(remember_bases, 0);

/* What a driver does for the program that calls it: a C library call, on
   the bindings of the program that loaded this library. */
AROS_LH1(char *, RandomholdGetEnv,
    AROS_LHA(const char *, name, A0),
    struct RandomholdBase *, RandomholdBase, 5, Randomhold)
{
    AROS_LIBFUNC_INIT

    return getenv(name);

    AROS_LIBFUNC_EXIT
}
