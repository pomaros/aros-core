/*
    Copyright (C) 1995-2011, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Desc: header file for libupath.a
*/

#ifndef __UPATH_H__
#define __UPATH_H__

#include <aros/system.h>

__BEGIN_DECLS

const char * __path_u2a(const char *upath);
const char * __path_a2u(const char *apath);
/* __path_u2a() whatever the calling program's path convention */
const char * __path_u2a_always(const char *upath);

__END_DECLS

#endif /* !__UPATH_H */
