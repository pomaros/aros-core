#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>. Distributed under the AROS Public License 1.1.
"""elfresolve must not change what a program is in memory. run.py [PROGRAM...] also checks these programs."""
import os, pathlib, subprocess, sys, tempfile
here = pathlib.Path(__file__).resolve().parent
tool = here.parents[4] / 'tools/elfresolve/elfresolve.c'
clang = os.environ.get('CLANG', 'clang')
def run(*a, ok=True):
    p = subprocess.run([str(x) for x in a], capture_output=True, text=True)
    if ok and p.returncode: sys.exit(f"FAIL {' '.join(map(str, a))}\n{p.stderr}")
    return p
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d); san = ['-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    text = tool.read_text()
    def build(name, source, *flags):
        (d / (name + '.c')).write_text(source); run('cc', '-O2', '-Wall', '-Wextra', '-Werror', *flags, d / (name + '.c'), '-o', d / name); return d / name
    production = build('elfresolve', text, *san); compare = build('compare', (here / 'compare.c').read_text())
    objects = []
    for name, flags in ('near', []), ('far', ['-DFAR']):
        # Debug information and -r give the symbols and section symbols of a program.
        run(clang, '--target=aarch64-none-elf', '-c', *flags, here / 'test.S', '-o', d / name); objects.append(d / name)
    def check(resolver, program, *options):
        out = d / 'out'; p = run(resolver, *options, program, out, ok=False)
        if p.returncode: return False, p.stderr
        q = run(compare, program, out, ok=False)
        return q.returncode == 0, p.stdout + q.stdout + q.stderr
    for program in objects + [pathlib.Path(p) for p in sys.argv[1:]]:
        for options in (), ('-s',):
            good, says = check(production, program, *options)
            print(program.name, *options, says.strip())
            if not good: sys.exit('FAIL')
            if 'relocations 0' in says or ' 0 relocations applied' in says: sys.exit('FAIL: nothing applied')
    for name, old, new in (
        ('distance', 'r.addend - r.offset)', 'r.addend - r.offset + 4)'),
        ('reach', '!fits(distance, 26, 2)', '0'),
        ('drops-addend', 'r.addend += sym[index].value;', 'r.addend = sym[index].value;'),
        ('any-section', 'section == sh[i].info && apply', 'apply'),
        ('tls', '!section && !tls)', '!section)'),
        ('symbol-zero', 'if (index) number', 'number'),
        ('renumber', 'number[i] = at;', 'number[i] = at + 1;'),
    ):
        assert text.count(old) == 1, name
        mutant = build('mutant', text.replace(old, new), '-Wno-error')
        if all(check(mutant, o, '-s')[0] for o in objects): sys.exit('FAIL: control ' + name + ' passes')
        print('control', name, 'fails as it must')
    (d / 'cut').write_bytes(objects[0].read_bytes()[:-70])
    assert run(production, '-s', d / 'cut', d / 'out', ok=False).returncode == 1
print('PASS')
