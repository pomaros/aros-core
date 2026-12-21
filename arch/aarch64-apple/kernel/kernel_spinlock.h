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
#endif
#include "../../aarch64-native/kernel/kernel_spinlock.h"
#endif
