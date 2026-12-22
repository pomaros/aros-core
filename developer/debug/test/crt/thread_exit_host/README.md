<!-- Copyright (C) 2026 John KNIPPER <code@jkn.me> -->
<!-- SPDX-License-Identifier: APL-1.1 -->

# Worker exit status

Run `python3 -B developer/debug/test/crt/thread_exit_host/run.py`.
The fixture compiles the worker branches of stdc startup and the posixc
signal provider with ASan and UBSan. It checks the process fallback,
the callback chosen by each of two threading libraries, the original
worker's exit status including zero, a sibling stopped by the process
and a later explicit exit while the first process status stands.

Two negative controls replace the callback argument with a constant
and the process exit code. Exec, locking and delivery are modeled.
Native teardown, shared library lifetime and TLS destructors require
separate target coverage.
