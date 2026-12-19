#!/usr/bin/env python3
# Copyright (C) 2026, John KNIPPER <code@jkn.me>.
# Distributed under the AROS Public License 1.1.
"""Host fixture: AROSTCP's selection chain under several waiters per socket.

selenter(), unselect(), selwakeup(), socket_poll_arm(), socket_poll_disarm()
and struct newselbuf (api/amiga_generic.c), sbselqueue() and sowakeup()
(kern/uipc_socket2.c) are extracted from the production sources, unchanged,
and compiled after host-exec.h with ASan and UBSan. Socket buffers are
reduced to their selection fields; the TCP/IP stack itself does not run.
Legacy WaitSelect() waiters are modelled by their use of the engine (a
select buffer woken with wakeup(), unchained with unselect()).

--rev REV reads the sources at a git revision instead of the working tree,
to show a fixed defect failing at the revision before the fix.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
STACK = 'workbench/network/stacks/AROSTCP/bsdsocket'

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--output', type=Path, required=True, help='new directory outside the source tree')
p.add_argument('--rev', help='git revision of the AROSTCP sources (default: working tree)')
a = p.parse_args()
out = a.output.resolve()
if out == ROOT or ROOT in out.parents:
    p.error('output must be a new directory outside the source tree')
out.mkdir(parents=True, exist_ok=False)


def source(path):
    if a.rev:
        return subprocess.run(['git', '-C', str(ROOT), 'show', f'{a.rev}:{path}'], check=True,
                              text=True, stdout=subprocess.PIPE).stdout
    return (ROOT / path).read_text()


def function(text, name):
    """The definition of name: from the line holding its return type to the
    closing brace of its body (K&R parameter lists included)."""
    m = re.search(r'^[A-Za-z_][^\n;]*\b' + name + r'\s*\([^;{]*?\)\s*(?:[^{;]*;\s*)*\{', text, re.M | re.S)
    if not m:
        m = re.search(r'^[A-Za-z_][^\n;(]*\n' + name + r'\s*\([^;{]*?\)\s*(?:[^{;]*;\s*)*\{', text, re.M | re.S)
    if not m:
        raise SystemExit(f'{name} not found')
    depth, i = 0, m.end() - 1
    while True:
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[m.start():i + 1] + '\n'
        i += 1


generic = source(f'{STACK}/api/amiga_generic.c')
socket2 = source(f'{STACK}/kern/uipc_socket2.c')
struct = re.search(r'^struct newselbuf \{.*?^\};\n', generic, re.M | re.S).group(0)
arm = function(generic, 'socket_poll_arm')
takes_events = 'UWORD events' in arm.split('{', 1)[0]

model = r'''
#include <stdio.h>
#include <unistd.h>
#define AROS_POLL_IN 0x01
#define AROS_POLL_PRI 0x02
#define AROS_POLL_OUT 0x04
#define SB_SEL 0x08
#define SB_WAIT 0x04
#define SS_ASYNC 0x100
#define AMITCP 1
#define register
typedef char *caddr_t;
struct newselitem;
struct sockbuf { struct SignalSemaphore sb_sem; short sb_flags; ULONG sb_cc; struct newselitem *sb_sel; };
struct sigio_owner { struct Task *sigIOTask; ULONG sigIOMask; };
struct socket { struct sockbuf so_rcv, so_snd; short so_state; struct sigio_owner *so_pgid; };
struct SocketWaiter { struct newselbuf *sb; };
#define SOCKBUF_LOCK(sb) ObtainSemaphore(&(sb)->sb_sem)
#define SOCKBUF_UNLOCK(sb) ReleaseSemaphore(&(sb)->sb_sem)
static void wakeup(caddr_t chan) { (void)chan; }
static struct SignalSemaphore select_semaphore;
'''
unit = (HERE / 'host-exec.h').read_text() + model + struct
unit += '#define ARM_TAKES_EVENTS %d\n' % takes_events
for name in ('selenter', 'unselect', 'selwakeup'):
    unit += function(generic, name)
for name in ('sbselqueue', 'sowakeup'):
    unit += function(socket2, name)
unit += arm + function(generic, 'socket_poll_disarm')
unit += (HERE / 'select-cases.c').read_text()

src = out / 'fixture.c'
binary = out / 'fixture'
src.write_text(unit)
command = ['clang', '-std=gnu11', '-g', '-O1', '-pthread', '-Wall', '-Wno-unused-parameter',
           '-Wno-unused-function', '-Wno-deprecated-non-prototype', '-Wno-parentheses',
           '-Wno-knr-promoted-parameter', '-Werror=implicit-function-declaration',
           '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(src), '-o', str(binary)]
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=0',
           UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
for i, cmd in enumerate((command, [str(binary)])):
    r = subprocess.run(cmd, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=300)
    (out / f'{i}.log').write_text(r.stdout)
    if r.returncode:
        print(r.stdout[-6000:])
        raise SystemExit('socket selection fixture failed at step %d (sources: %s)'
                         % (i, a.rev or 'working tree'))
print((out / '1.log').read_text(), end='')
print('sources:', a.rev or 'working tree')
