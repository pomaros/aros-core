#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>.
# SPDX-License-Identifier: APL-1.1
"""Run the shared IPI call queues with the Apple port's mask, predicate and serve code on two simulated CPUs."""
import argparse
from pathlib import Path
import re
import resource
import subprocess
import tempfile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--core', type=Path, default=here.parents[4])
parser.add_argument('--cc', default='clang')
args = parser.parse_args()
core = args.core.resolve()
shared = (core / 'rom/kernel/kernel_ipicall.c').read_text()
port = (core / 'arch/aarch64-apple/kernel/kernel_ipiport.h').read_text()
apple = (core / 'arch/aarch64-apple/kernel/kernel_ipi.c').read_text()


def between(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


def replace_once(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)


# The shared code as it is, without its includes.
shared = re.sub(r'^#include[^\n]*\n', '', shared, flags=re.M)

# The port's mask functions and the Apple serve code, with the DAIF accesses
# made to the simulated CPU's word.
masks = between(port, 'static inline ULONG krnIPIPortIntrDisable(void)', '#endif /* __AROSEXEC_SMP__ */')
masks = replace_once(masks, '__asm__ volatile("mrs %0, daif\\n\\tmsr daifset, #3" : "=r"(daif) :: "memory");',
                     'daif = host_daif[this_cpu]; host_daif[this_cpu] |= 0xc0;')
masks = replace_once(masks, '__asm__ volatile("msr daifclr, #2" ::: "memory");',
                     'host_daif[this_cpu] &= ~UINT64_C(0x80);')
masks = replace_once(masks, '__asm__ volatile("msr daifclr, #1" ::: "memory");',
                     'host_daif[this_cpu] &= ~UINT64_C(0x40);')
predicate = between(apple, 'BOOL krnIPIPortCanServe(void)', '/* Interrupt one CPU')
predicate = replace_once(predicate, '__asm__ volatile("mrs %0, daif" : "=r"(daif));',
                         'daif = host_daif[this_cpu];')
serve = between(apple, 'static void run_calls(void)', 'void core_SendIPI(')
apple_code = predicate + serve
for text in (masks, apple_code, shared):
    assert not re.search(r'\b(?:asm|__asm__)\b', text), 'privileged inline assembly left in the fixture'

alloc = between(shared, 'static struct KrnIPICall *krnIPICallAlloc(void)', 'ULONG krnIPICall(')
inline_serve = '        if (krnIPIPortCanServe())\n            krnIPIPortServe();\n        krnIPIPortPause();'
assert alloc.count(inline_serve) == 1
variants = {
    'production': (masks, shared, apple_code, None),
    # The restore loses an IRQ mask that was set on entry.
    'lost-mask': (replace_once(masks, 'if (!(flags & 0x80))', 'if (1)'), shared, apple_code,
                  'host_daif[0] == m'),
    # The native FIQ-only predicate: an IRQ-masked CPU under the virtual GIC
    # would wait for an interrupt it cannot take.
    'fiq-only': (masks, shared, replace_once(apple_code, 'UINT64_C(0xc0)', 'UINT64_C(0x40)'),
                 '!!krnIPIPortCanServe() == expected'),
    # A sender with an empty pool waits without running its own calls.
    'no-inline-serve': (masks, shared.replace(alloc, alloc.replace(inline_serve, '        krnIPIPortPause();')),
                        apple_code, 'runs[0] == (unsigned)expected'),
    # Hooks run from a sender without the Disable() level they rely on.
    'serve-without-nest': (masks, shared,
                           replace_once(replace_once(apple_code, '    IDNESTCOUNT_INC;\n', ''), '    IDNESTCOUNT_DEC;\n', ''),
                           'run_daif == 0xc0 && run_idnest == 0'),
    # A reserve that waits for an entry, as an ordinary call does.
    'reserve-waits': (masks, replace_once(shared, '    return krnIPICallTake(&queues);\n}\n\nvoid krnIPICallCommit',
                                          '    (void)queues;\n    return krnIPICallAlloc();\n}\n\nvoid krnIPICallCommit'),
                      apple_code, 'reserve-does-not-wait'),
    # An entry given back unused is lost to the pool.
    'unreserve-loses-entry': (masks, replace_once(shared, '    krnIPICallRelease(krnIPIData(mycpu), mycpu, reserved);\n',
                                                  '    (void)mycpu; (void)reserved;\n'),
                              apple_code, 'reserve-after-unreserve'),
    # A committed call never reaches its target.
    'commit-not-sent': (masks, replace_once(shared, '    krnIPICallSend(krnIPIData(cpu), cpu, reserved, hook, nargs, args, NULL);\n',
                                            '    (void)cpu; (void)reserved; (void)hook; (void)nargs; (void)args;\n'),
                        apple_code, 'committed-call-runs'),
}

# Assertion failures in negative controls must not leave core dumps.
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
template = (here / 'harness.c.in').read_text()
with tempfile.TemporaryDirectory(prefix='aros-ipi-host-') as temporary:
    temp = Path(temporary)
    for label, (port_code, shared_code, apple_part, expected) in variants.items():
        cfile = temp / f'{label}.c'
        binary = cfile.with_suffix('')
        cfile.write_text(template.replace('@PORT@', port_code).replace('@SHARED@', shared_code)
                         .replace('@APPLE@', apple_part))
        subprocess.run([args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-fsanitize=address,undefined', '-DEXPECTED_IPI_MASK=0xc0',
                        str(cfile), '-o', str(binary)], check=True, timeout=60)
        result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
        if label == 'production':
            assert result.returncode == 0, result.stdout + result.stderr
            print('apple: production call queues and port PASS')
        else:
            assert result.returncode != 0 and 'Assertion' in result.stderr and expected in result.stderr, (
                f'apple: negative control {label} was not rejected as intended\n' + result.stderr)
            print(f'apple: negative control {label} rejected')
print('PASS host contract only; no real interrupts, inter-CPU concurrency or guest scheduling exercised')
