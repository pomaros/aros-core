/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 * Exec is linked on its own: what rom/exec calls in the kernel by name is
 * reached through the bridge table instead of a cross-module ELF import. */
#include "smp_api.h"
void core_SysCallReschedTask(struct Task *task, ULONG state)
{ AROSAppleExecSMPAPIGet()->resched_task(task, state); }
void core_SysCallRemSwitch(void) { AROSAppleExecSMPAPIGet()->rem_switch(); }
int core_DoCallIPI(struct Hook *hook, void *cpu_mask, int async, int nargs, IPTR *args, APTR kb)
{ return AROSAppleExecSMPAPIGet()->do_call_ipi(hook, cpu_mask, async, nargs, args, kb); }
void core_CancelCallIPIs(APTR hook, IPTR arg) { AROSAppleExecSMPAPIGet()->cancel_call_ipis(hook, arg); }
APTR core_TryClaimCallIPI(int cpu) { return AROSAppleExecSMPAPIGet()->try_claim_call_ipi(cpu); }
void core_CommitCallIPI(APTR claim, int cpu, struct Hook *hook, int nargs, IPTR *args)
{ AROSAppleExecSMPAPIGet()->commit_call_ipi(claim, cpu, hook, nargs, args); }
void core_AbortCallIPI(APTR claim) { AROSAppleExecSMPAPIGet()->abort_call_ipi(claim); }
