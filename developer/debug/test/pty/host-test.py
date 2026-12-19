#!/usr/bin/env python3
# Copyright (C) 2026, John KNIPPER <code@jkn.me>.
# Distributed under the AROS Public License 1.1.
"""Host fixture: the PTY: line discipline engine (workbench/fs/pty/ptyld.c).

ptyld.c is compiled unchanged with host-cases.c against the posixc
<termios.h>, with ASan and UBSan on, and run. Each case prints one
"[PTYLD] PASS|FAIL <name>" line, then "[PTYLD] result=...". This does not run
AROS: the handler's packets, the posixc functions and the processes are
qualified by the target test (PtyTest).
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PTY = ROOT / 'workbench/fs/pty'

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--output', type=Path, required=True, help='new directory outside the source tree')
p.add_argument('--cc', default=os.environ.get('CC', 'clang'))
a = p.parse_args()
out = a.output.resolve()
if out == ROOT or ROOT in out.parents:
    p.error('output must be a new directory outside the source tree')
out.mkdir(parents=True, exist_ok=False)

exe = out / 'ptyld-fixture'
cmd = [a.cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
       '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
       '-I', str(HERE / 'hostinc'), '-I', str(PTY),
       str(PTY / 'ptyld.c'), str(HERE / 'host-cases.c'), '-o', str(exe)]
subprocess.run(cmd, check=True)
run = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stdout.write(run.stdout)
sys.stderr.write(run.stderr)
(out / 'output.txt').write_text(run.stdout + run.stderr)
ok = run.returncode == 0 and '[PTYLD] result=PASS' in run.stdout
sys.exit(0 if ok else 1)
