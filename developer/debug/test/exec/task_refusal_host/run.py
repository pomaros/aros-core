#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>.
# SPDX-License-Identifier: APL-1.1
"""Run the production refusal record and its wording on the host.

HOST evidence only: the ring that keeps what the system refused to a task
(rom/exec/refusal.h) and the sentences a launcher shows
(rom/task/DescribeTaskRefusal.c). Each variant below must fail.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess

here = Path(__file__).resolve().parent
root = here.parents[4]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=False)

public = (root / 'rom/task/task_refusal.h').read_text()
public = public.replace('#include <exec/types.h>\n', '')
record = (root / 'rom/exec/refusal.h').read_text()
for line in ('#include <exec/tasks.h>\n', '#include <resources/task_refusal.h>\n', '#include "etask.h"\n'):
    assert record.count(line) == 1, line
    record = record.replace(line, '')
describe = (root / 'rom/task/DescribeTaskRefusal.c').read_text()
for line in ('#include <exec/memory.h>\n', '#include <proto/exec.h>\n', '#include "task_intern.h"\n',
             '#include <proto/task.h>\n'):
    assert describe.count(line) == 1, line
    describe = describe.replace(line, '')

# The attribute bits come from the system header, not from this test.
memory = (root / 'compiler/include/exec/memory.h').read_text(encoding='latin-1')
flags = []
for name in ('MEMF_CHIP', 'MEMF_24BITDMA', 'MEMF_31BIT'):
    match = re.search(r'#define\s+' + name.replace('MEMF_', 'MEMB_') + r'\s+(\d+)', memory)
    assert match, name
    flags.append(f'-D{name}=(1UL<<{match.group(1)})')

fold = 'if (refusal_Same(slot, refusal))'
oldest = 'first = (iet->iet_RefusalNext + TASK_REFUSAL_COUNT - held) % TASK_REFUSAL_COUNT;'
clear = 'iet->iet_RefusalCount = 0;'
bare = "if (!task || !(task->tc_Flags & TF_ETASK))"
terminate = 'd.buffer[d.length < d.size ? d.length : d.size - 1] = 0;'
first_size = 'return a->tr_Arg2 == b->tr_Arg2;'
handled = 'if (refusal->tr_Flags & TRF_HANDLED)'
forget_next = 'iet->iet_RefusalNext = (base + held - 1) % TASK_REFUSAL_COUNT;'
forget_newest = 'for (i = held; i-- > 0; )'
for needle in (fold, oldest, clear, bare, first_size, handled, forget_next, forget_newest):
    assert record.count(needle) == 1, needle
assert describe.count(terminate) == 1

variants = {
    'production': (record, describe),
    # Every retry becomes a refusal of its own and pushes the others out.
    'no-folding': (record.replace(fold, 'if (0)'), describe),
    # Memory refusals with different attributes are taken for one.
    'fold-any-memory': (record.replace(first_size, 'return TRUE;'), describe),
    # The newest is returned first.
    'wrong-order': (record.replace(oldest, 'first = iet->iet_RefusalNext;'), describe),
    # Clearing leaves the record in place.
    'no-clear': (record.replace(clear, ''), describe),
    # A task without an ETask is dereferenced.
    'no-etask-check': (record.replace(bare, 'if (!task)'), describe),
    # A refusal the task went on without is recorded like any other.
    'handled-recorded': (record.replace(handled, 'if (0)'), describe),
    # Taking one out leaves the place of the next refusal where it was.
    'forget-keeps-next': (record.replace(forget_next, ''), describe),
    # Nothing is ever taken out.
    'forget-nothing': (record.replace(forget_newest, 'for (i = 0; i-- > 0; )'), describe),
    # A cut text is left without its terminator.
    'unterminated': (record, describe.replace(terminate, 'if (d.length < d.size) d.buffer[d.length] = 0;')),
}
results = []
for name, (record_text, describe_text) in variants.items():
    directory = args.output / name
    directory.mkdir()
    (directory / 'task_refusal.h').write_text(public)
    (directory / 'refusal_production.h').write_text(record_text)
    (directory / 'describe_production.h').write_text(describe_text)
    binary = directory / 'host'
    build = subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function',
                            '-Wno-missing-field-initializers', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', f'-I{directory}', *flags,
                            str(here / 'host.c'), '-o', str(binary)], capture_output=True, text=True)
    code = subprocess.run([str(binary)], capture_output=True, text=True).returncode if build.returncode == 0 else None
    results.append({'variant': name, 'built': build.returncode == 0, 'exit': code})
    (directory / 'build.txt').write_text(build.stderr)
ok = all((r['built'] and r['exit'] == 0) if r['variant'] == 'production' else (r['built'] and r['exit'] != 0)
         for r in results)
(args.output / 'result.json').write_text(json.dumps({'status': 'PASS' if ok else 'FAIL', 'variants': results}, indent=1))
print('task-refusal', 'PASS' if ok else 'FAIL', results)
raise SystemExit(0 if ok else 1)
