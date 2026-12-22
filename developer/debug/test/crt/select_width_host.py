#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER
# Distributed under the AROS Public License 1.1.
"""Exercise the POSIX select adapter with separately compiled old and new callers."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4] / "compiler/crt/posixc"
header = (root / "include/aros/posixc/sys/select.h").read_text()
poll = (root / "__posixc_poll.c").read_text()
# Host libc provides allocation and the poll/time types. Give AROS sets
# private names so a host definition cannot silently choose their size.
common = r"""
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#undef NFDBITS
#undef NBBY
#undef FD_SET
#undef FD_CLR
#undef FD_ISSET
#undef FD_COPY
#undef FD_ZERO
#undef FD_SETSIZE
#define AROS_32BIT_TYPE int
#define fd_mask aros_fd_mask
#define fd_set aros_fd_set
#ifdef CALLER_SIZE
#define FD_SETSIZE CALLER_SIZE
#endif
""" + header[header.index("#define NBBY"):header.index("__BEGIN_DECLS")]
adapter = common + r"""
_Static_assert(FD_SETSIZE == 1024, "default descriptor set width");
#define POLL_STACK_ENTRIES 8
#define AllocVec(bytes,flags) malloc(bytes)
#define FreeVec free
static int __posixc_wait(struct pollfd *fds, nfds_t count,
                         const struct timeval *timeout, const sigset_t *mask) {
    (void)timeout;
    (void)mask;
    for (nfds_t i = 0; i < count; ++i)
        fds[i].revents = fds[i].events & (fds[i].fd == 0 ? 0 : (POLLIN|POLLOUT|POLLPRI));
    return (int)count;
}
""" + poll[poll.index("int __posixc_select("):] + r"""
int run_select(int nfds, void *r, void *w, void *x) {
    return __posixc_select(nfds,r,w,x,NULL,NULL);
}
"""
caller = common + r"""
int run_select(int, void *, void *, void *);
int main(void) {
    _Static_assert(sizeof(fd_mask) == 4, "word size");
    _Static_assert(sizeof(fd_set) == FD_SETSIZE / 8, "set size");
    fd_set *r = malloc(sizeof(*r)), *w = malloc(sizeof(*w)), *x = malloc(sizeof(*x));
    assert(r && w && x);
    assert(run_select(0,NULL,NULL,NULL) == 0);
    for (int n = 1; n <= FD_SETSIZE; ++n) {
        FD_ZERO(r); FD_ZERO(w); FD_ZERO(x);
        FD_SET(0,r);
        FD_SET(n-1,w); FD_SET(n-1,x);
        FD_SET(FD_SETSIZE-1,r);
        int ready = run_select(n,r,w,x);
        assert(ready == (n > 1 ? 2 : 0) + (n == FD_SETSIZE));
        assert(!FD_ISSET(0,r) && FD_ISSET(FD_SETSIZE-1,r));
        assert(!!FD_ISSET(n-1,w) == (n > 1) && !!FD_ISSET(n-1,x) == (n > 1));
    }
    FD_ZERO(w);
    for (int i = 1; i < FD_SETSIZE; ++i) FD_SET(i,w);
    assert(run_select(FD_SETSIZE,NULL,w,NULL) == FD_SETSIZE-1);
    for (int i = 1; i < FD_SETSIZE; ++i) assert(FD_ISSET(i,w));
    free(x); free(w); free(r);
}
"""
with tempfile.TemporaryDirectory() as temp:
    d = Path(temp)
    (d / "adapter.c").write_text(adapter)
    (d / "caller.c").write_text(caller)
    cc = [os.environ.get("CC", "cc"), "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
          "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    subprocess.run(cc + ["-c", "adapter.c"], cwd=d, check=True)
    for width in (64, 1024, 2048):
        subprocess.run(cc + [f"-DCALLER_SIZE={width}", "caller.c", "adapter.o", "-o", "test"],
                       cwd=d, check=True)
        subprocess.run([d / "test"], cwd=d, check=True)
        print(f"PASS {width} caller, nfds 0..{width}, read/write/except and dense sets")
