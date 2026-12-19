<!-- Copyright (C) 2026 John KNIPPER <code@jkn.me>. -->
<!-- Licensed under the AROS Public License (APL), Version 1.1. -->

# Native socket batch poll

`AROS_SOCKET_POLL_BATCH` (operation 17 on native vector 139) takes a
`length`-entry array of `struct aros_socket_pollfd` in `buffer` (a signed
32-bit descriptor and signed 16-bit `events` and `revents`, the layout of
Rust libc's `pollfd`) and a millisecond timeout in `arg1` (`-1` waits without
limit, other negative values are `EINVAL`).

It is a thin caller of fd.library's `FD_Poll()` (version 54), the one
readiness wait every owner reports to. Semantics are therefore those of
`FD_Poll()` (`<libraries/fd.h>`) and of posixc's `poll()`: one deadline over
spurious wakes, a zero-entry array is a real timed wait, negative descriptors
are ignored, a number that leads nowhere reports `POLLNVAL`, `POLLERR` and
`POLLHUP` are reported unasked, each entry is leased for the whole wait so a
concurrent close cannot redirect it. Sockets, event counters (`eventfd()`)
and buffers are reached by number. A posixc descriptor (a pipe, a file) has
no registry hooks: the operation fails with `EOPNOTSUPP` for it. Programs
that mix pipes with sockets call posixc's `poll()`, which resolves its own
descriptors; this operation stays for the Rust adapters until they move to
`poll()`.

The readiness semantics are qualified by
`developer/debug/test/readiness` (host fixture `test.py` over the
production fd.library sources, and `ReadinessTest` on a running AROS). The
earlier host fixture of this directory extracted the socket-only wait loop
that `FD_Poll()` replaced, and was removed with it.

`tools/crosstools/rust/unmodified/ABI/network-abi.py` compares native poll
records with the actual std or application libc rlib, including layouts,
scalar widths and readiness constants.

`probe-build.py` builds `RustPollProbe` in fresh private output with the C
adapter and a reused precompiled std. It requires `--sdk`, `--std-build`,
`--crosstools` and `--output`; the std and SDK inputs remain read-only. The
probe needs a batch-capable AROSTCP at runtime; link success alone does not
qualify it. It checks UDP batch readiness, negative and invalid descriptors,
empty and unrequested-event deadlines, stream hangup, a pending loopback UDP
error and the refusal of a pipe. Success requires all six case markers, its
final `AROS_POLL result=PASS cases=6` and a clean supervised return.
