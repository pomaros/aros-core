/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 * The AArch64 lock steps, with this platform's EL0-readable CPU anchor. */
#ifndef APPLE_KERNEL_SPINLOCK_H
#define APPLE_KERNEL_SPINLOCK_H
#include "../exec/tls.h"
#if defined(__AROSEXEC_SMP__)
/* A CPU spinning on a lock with IRQ/FIQ masked (ObtainSystemLock with
 * LOCKF_DISABLE, scheduler paths) never takes the memory IPI. If the lock
 * holder is the page-table rendezvous owner, the owner times out after 2 s
 * and the mapping change fails. The spinner joins the rendezvous instead. */
void AROSAppleMemoryRendezvousPoll(void);
#define KRN_SPIN_PAUSE_HOOK() AROSAppleMemoryRendezvousPoll()
/* A lock nobody releases: say which, and get the log out (rescue.c). The
 * pause also ends without a release: platform_timer.c turns the counter's
 * event stream on. */
#include "rescue.h"
#define krnSpinWaitDecl int waited = 0;
#define krnSpinWaitBegin(lock) \
    (waited = 1, AROSAppleKernelLockWait((lock), __builtin_return_address(0)))
#define krnSpinWaitEnd() \
    do { if (waited) AROSAppleKernelLockWait(NULL, NULL); } while (0)
#endif
#include "../../aarch64-native/kernel/kernel_spinlock.h"
#endif
