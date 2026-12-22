#!/usr/bin/env python3
# Copyright (C) 2026, John KNIPPER <code@jkn.me>.
# Distributed under the AROS Public License 1.1.
"""Host fixture: the production fd.library readiness wait and event counter.

The registry (fd_alloc, fd_hooks, fd_lease), fd_buffer, fd_event and fd_poll
sources are compiled unchanged after host-exec.h, which models Exec signals,
Wait(), semaphores and timer.device on POSIX threads with real monotonic
deadlines. ASan and UBSan are on. This does not run AROS: guest scheduling,
the TCP/IP provider and the PIPE: handler are qualified by the target test.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FD = ROOT / 'workbench/libs/fd'


def strip(path):
    return '\n'.join(line for line in path.read_text().splitlines()
                     if not line.startswith('#include')) + '\n'


p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--output', type=Path, required=True, help='new directory outside the source tree')
a = p.parse_args()
out = a.output.resolve()
if out == ROOT or ROOT in out.parents:
    p.error('output must be a new directory outside the source tree')
out.mkdir(parents=True, exist_ok=False)

inputs = [FD / n for n in ('include/fd.h', 'fd_private.h', 'fd_alloc.c', 'fd_hooks.c',
                           'fd_lease.c', 'fd_program.c', 'fd_buffer.c', 'fd_event.c', 'fd_poll.c')]
inputs += [HERE / 'host-exec.h', HERE / 'cases.c', Path(__file__).resolve()]
digest = {str(x.relative_to(ROOT)): hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}

header = strip(FD / 'include/fd.h')
# The library's prototypes take no base; the host build passes it explicitly.
header = re.sub(r'^(?:LONG|ULONG|BOOL|void|APTR|fd_owner_t|const struct fd_hooks \*)\s*FD_\w+\([^;]*;', '',
                header, flags=re.M)
unit = (HERE / 'host-exec.h').read_text() + header + strip(FD / 'fd_private.h')
unit += ''.join(strip(FD / n) for n in ('fd_alloc.c', 'fd_hooks.c', 'fd_lease.c', 'fd_program.c'))
unit += '''static struct fd_base registry;
#define FD_Alloc(a,b,c,d) FD_Alloc(a,b,c,d,&registry)
#define FD_Reserve(a,b,c) FD_Reserve(a,b,c,&registry)
#define FD_Free(a,b) FD_Free(a,b,&registry)
#define FD_Acquire(a,b) FD_Acquire(a,b,&registry)
#define FD_Release(a) FD_Release(a,&registry)
#define FD_RetireOwner(a,b,c,d,e,f) FD_RetireOwner(a,b,c,d,e,f,&registry)
#define FD_SetOwnerHooks(a,b) FD_SetOwnerHooks(a,b,&registry)
#define FD_GetOwner(a) FD_GetOwner(a,&registry)
#define FD_NewProgram() FD_NewProgram(&registry)
#define FD_EnterProgram(a,b) FD_EnterProgram(a,b,&registry)
#define FD_EndProgram(a) FD_EndProgram(a,&registry)
#define FD_Adopt(a) FD_Adopt(a,&registry)
'''
for name in ('fd_buffer.c', 'fd_event.c', 'fd_poll.c'):
    unit += strip(FD / name)
unit += (HERE / 'cases.c').read_text().replace('static struct fd_base registry;', '', 1)
source = out / 'fixture.c'
binary = out / 'fixture'
source.write_text(unit)
command = ['clang', '-std=gnu11', '-g', '-O1', '-pthread', '-Wall', '-Wextra',
           '-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-function',
           '-Werror=implicit-function-declaration', '-fsanitize=address,undefined',
           '-fno-omit-frame-pointer', str(source), '-o', str(binary)]
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=1',
           UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
for i, cmd in enumerate((command, [str(binary)])):
    r = subprocess.run(cmd, env=env, text=True, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=120)
    (out / f'{i}.log').write_text(r.stdout)
    if r.returncode:
        print(r.stdout)
        raise SystemExit('readiness host fixture failed at step %d' % i)
after = {str(x.relative_to(ROOT)): hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}
if after != digest:
    raise SystemExit('sources changed during the fixture')
(out / 'result.json').write_text(json.dumps({
    'readiness_host': 'PASS', 'source_sha256': digest, 'sanitizers': ['address', 'undefined'],
    'fd_library_code': 'ACTUAL_SOURCE', 'exec': 'MODELED_ON_PTHREADS',
    'deadlines': 'REAL_MONOTONIC', 'aros_guest': 'NOT_RUN_HERE', 'command': command}, indent=2) + '\n')
print((out / '1.log').read_text(), end='')
