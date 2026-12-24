/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: what a driver needs besides util/disk_cache.h for its shader cache.
*/

#ifndef MESA_DISK_CACHE_AROS_H
#define MESA_DISK_CACHE_AROS_H

#include <stdbool.h>
#include "util/mesa-blake3.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Add the contents of a module's file to the hash. A driver identifies its
 * build by the files the compiler consists of (AROS modules have no build
 * ID): what it stores is then never read by another build. False when the
 * file cannot be read. */
bool disk_cache_aros_hash_file(const char *name, blake3_hasher *ctx);

#ifdef __cplusplus
}
#endif

#endif /* MESA_DISK_CACHE_AROS_H */
