/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 */
#ifndef DOS_PAGER_IO_H
#define DOS_PAGER_IO_H
#include <dos/dos.h>
#include <stdint.h>
#include <stddef.h>

/* Internal pager task adapter. The caller has already checked read access,
 * pins the source during retention and owns the returned independent handle.
 * Invoke from a DOS Process outside all mapping, handler and PTE locks.
 * After the last view and all worker leases retire, Close the handle once.
 * Pass a pointer to that BPTR as context, or embed it as the first member. */
BPTR DosPagerRetain(BPTR source);
int DosPagerReadAt(void *context, uint64_t position, void *target, size_t count,
    size_t *actual);
#endif
