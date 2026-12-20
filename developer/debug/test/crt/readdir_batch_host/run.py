#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# HOST check of compiler/crt/posixc/__dirdesc.c, the directory stream code
# behind opendir()/readdir()/seekdir(). The production file is compiled
# unchanged against model.h, a model of the dos.library calls it makes, with
# AddressSanitizer and UndefinedBehaviorSanitizer, and every scenario of
# test.c runs. Then each mutation below breaks one rule of the code; the
# scenarios must catch every one of them.
#
# usage: run.py [--cc CC] [--keep]

import argparse
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
POSIXC = HERE.parents[4] / 'compiler/crt/posixc'
SCENARIOS = ['listing', 'restart', 'seek', 'cursor', 'changes', 'reorder',
             'badfd']

# Every header __dirdesc.c and __dirdesc.h include from AROS
STUBS = ['aros/debug.h', 'proto/exec.h', 'proto/dos.h', 'dos/dos.h',
         'dos/dosextens.h', 'dos/exall.h', 'exec/types.h', 'dirent.h',
         'aros/types/off_t.h', '__posixc_intbase.h', '__fdesc.h']

# (name, text in __dirdesc.c, replacement)
MUTATIONS = [
    ('final batch dropped',
     '    if (!entries)\n        return 0;',
     '    if (!entries || !dir->eac)\n        return 0;'),
    ('no ExAllEnd',
     'ExAllEnd(dir->scanlock,', '(void)(dir->scanlock,'),
    ('scan on the descriptor\'s lock',
     '    if (!dir->ownlock)\n        dir->ownlock = DupLock(lock);\n', ''),
    ('ExNext() on the descriptor\'s lock',
     'if (!ExNext(dir->ownlock ? dir->ownlock : lock, fib))',
     'if (!ExNext(lock, fib))'),
    ('resume by count only',
     '    if (!dir->seenlost\n', '    if (0\n'),
    ('resume does not pass over returned entries',
     '    dir->skip = dir->taken;\n    if (!dir->taken)\n        return;',
     '    dir->skip = dir->taken;\n    if (dir->taken)\n        return;'),
    ('seek always reads again',
     'dir->batched = dir->resume == __DIR_RESUME_NONE;',
     'dir->batched = FALSE;'),
    ('seek forward restarts',
     '    if (offset < dir->pos)\n    {\n        dir_restart(dir, lock);',
     '    if (1)\n    {\n        dir_restart(dir, lock);'),
    ('descriptor looked up for every entry',
     '            && !(dir->source == __DIR_EXALL && dir->next)\n', ''),
    ('scan continued on a lock the descriptor no longer holds',
     '\n        || (dir->eac && dir->scanlock != dir->ownlock\n'
     '        && dir->scanlock != *lock))', ')'),
    ('ExNext() on a descriptor reused for another directory',
     "    if (!*lock || ((struct FileLock *)BADDR(*lock))->fl_Key != dir->key\n"
     "        || (dir->eac",
     "    if (!*lock\n        || (dir->eac"),
    ('IoErr read after other calls',
     '        error = more ? 0 : IoErr();\n',
     '        error = 0;\n'),
    ('empty batch taken for the end',
     'while (more && !entries && ++empty < DIR_EMPTY_BATCHES);',
     'while (0);'),
]


def build(work, source, cc, name):
    d = work / name
    d.mkdir()
    for stub in STUBS:
        p = d / 'include' / stub
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text('#include "model.h"\n')
    shutil.copy(HERE / 'model.h', d / 'include' / 'model.h')
    (d / '__dirdesc.c').write_bytes(source)
    shutil.copy(POSIXC / '__dirdesc.h', d / '__dirdesc.h')
    exe = d / 'test'
    cmd = [cc, '-std=gnu99', '-g', '-O1', '-Wall', '-Wextra',
           '-Wno-unused-parameter', '-fno-omit-frame-pointer',
           '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
           '-I', str(d), '-I', str(d / 'include'),
           str(d / '__dirdesc.c'), str(HERE / 'test.c'), '-o', str(exe)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        return None, r.stderr
    return exe, r.stderr


def run(exe, scenario):
    r = subprocess.run([str(exe), scenario], capture_output=True, text=True,
                       timeout=120)
    return r.returncode == 0 and (scenario + ' PASS') in r.stdout, \
        (r.stdout + r.stderr).strip().splitlines()


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--cc', default='clang')
    a.add_argument('--keep', action='store_true')
    a = a.parse_args()
    source = (POSIXC / '__dirdesc.c').read_bytes()
    work = pathlib.Path(tempfile.mkdtemp(prefix='readdir_batch_host.'))
    failed = 0
    try:
        exe, warnings = build(work, source, a.cc, 'base')
        if not exe:
            print('build FAIL')
            return 1
        if warnings.strip():
            print(warnings.strip())
            failed += 1
        for s in SCENARIOS:
            ok, out = run(exe, s)
            print('%-8s %s' % (s, 'PASS' if ok else 'FAIL'))
            if not ok:
                failed += 1
                print('\n'.join('    ' + l for l in out[-12:]))
        for i, (name, old, new) in enumerate(MUTATIONS):
            text = source.decode('latin-1')
            if text.count(old) != 1:
                print('mutation "%s": text not found once' % name)
                failed += 1
                continue
            exe, _ = build(work, text.replace(old, new).encode('latin-1'),
                           a.cc, 'mutation%d' % i)
            caught = [s for s in SCENARIOS if exe and not run(exe, s)[0]]
            print('mutation %-42s %s' % ('"%s"' % name,
                  'caught by ' + ', '.join(caught) if caught else 'MISSED'))
            if not caught:
                failed += 1
    finally:
        if a.keep:
            print('kept', work)
        else:
            shutil.rmtree(work)
    print('readdir_batch_host result=%s' % ('PASS' if not failed else 'FAIL'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
