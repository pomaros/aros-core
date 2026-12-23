#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>.
# SPDX-License-Identifier: APL-1.1
"""Execute Signal and its IPI callback with a deliberately delayed IPI queue."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=False)
source = (here.parents[4] / 'rom/exec/signal.c').read_text()
callback = source[source.index('AROS_UFH3(IPTR, signal_hook,'):
                  source.index('/*\n * Called from RemTask() once the task is terminal, before its')]
body = source[source.index('#if defined(__mc68000)'):]
wake = source[source.index('#define WAKE_CPUS'):
              source.index('/*\n * A task belongs to one CPU at a time')]
patience = '#define WAKE_PATIENCE   0x10000000'
assert wake.count(patience) == 1
wake = wake.replace(patience, '#define WAKE_PATIENCE 1000')
template = (here / 'host.c.in').read_text()
publish = 'pending = __atomic_fetch_or(&task->tc_SigRecvd, signalSet, __ATOMIC_SEQ_CST);'
late = '#if defined(__AROSEXEC_SMP__)\n    /*\n     * The state is read after the bits are set'
pending_only = 'if (signalSet && ((pending & signalSet) == signalSet))'
shortcut = pending_only[:-1] + ' &&\n            !(signalSet & task->tc_SigExcept))'
terminal = 'if ((state == TS_REMOVED) || (state == TS_TOMBSTONED) || (state == TS_INVALID))'
equal = '(targetPri == thisTask->tc_Node.ln_Pri)'
note, unnote = 'held = WakeBegin(task);', 'WakeEnd(held);'
for needle in (publish, late, shortcut, terminal, equal, note, unnote):
    assert body.count(needle) == 1, needle
assert callback.count('args[2] = 0;') == 1
armed = '!__atomic_load_n(&iet->iet_WaitArmed, __ATOMIC_SEQ_CST) &&'
except_bits = '!(task->tc_SigRecvd & task->tc_SigExcept);'
for needle in (armed, except_bits):
    assert callback.count(needle) == 1, needle
variants = {'production': body,
            # Publish the bits only on the path that does not forward.
            'delayed-bits': body.replace(publish, 'pending = task->tc_SigRecvd;')
                                .replace(late, '#if defined(__AROSEXEC_SMP__)\n    __AROS_ATOMIC_OR_L(task->tc_SigRecvd, signalSet);\n    /*\n     * The state is read after the bits are set'),
            # The forwarded call carries the bits seen when it was sent.
            'redeliver-cleared-bits': body,
            # Forward even when every bit was pending already.
            'forward-pending': body.replace(shortcut, 'if (0 && pending)'),
            # Treat a terminal task like any other.
            'forward-terminal': body.replace(terminal, 'if (0)'),
            # Wake an equal without asking the scheduler.
            'equal-wake-silent': body.replace(equal, '0'),
            # Look at the task without saying so, or say so for ever.
            'wake-unnoted': body.replace(note, 'held = NULL;'),
            'wake-note-kept': body.replace(unnote, '(void)held;')}
variants['skip-pending-exception'] = body.replace(shortcut, pending_only)
callbacks = {name: callback for name in variants}
callbacks['redeliver-cleared-bits'] = callback.replace('args[2] = 0;', 'args[2] = task->tc_SigRecvd;')
# Interrupt a running task that is not about to wait.
variants['interrupt-running'] = body
callbacks['interrupt-running'] = callback.replace(armed, '0 &&')
# Send nothing to a task that is about to wait.
variants['skip-armed'] = body
callbacks['skip-armed'] = callback.replace(armed, '')
# Send nothing for exception bits.
variants['skip-exception'] = body
callbacks['skip-exception'] = callback.replace(except_bits, '1;')
# Ask a CPU that has halted.
variants['ask-halted'] = body
callbacks['ask-halted'] = callback.replace('EXEC_CPU_ONLINE(cpu) && KrnCPUInMask', 'KrnCPUInMask')
for name in variants:
    if name != 'production':
        assert (variants[name], callbacks[name]) != (body, callback), name
expected = {'skip-pending-exception': 'queued == 1 && task.tc_SigRecvd == mask && !disables',
            'delayed-bits': 'task.tc_SigRecvd == mask',
            'redeliver-cleared-bits': '!task.tc_SigRecvd && task.tc_State == TS_WAIT',
            'forward-pending': '!queued && task.tc_SigRecvd == (mask | other)',
            'forward-terminal': '!queued && task.tc_SigRecvd == mask',
            'equal-wake-silent': 'preempted == 0 && switch_asked == 1',
            'wake-unnoted': 'noted while sent',
            'wake-note-kept': 'note gone after Signal',
            'interrupt-running': 'task.tc_SigRecvd == mask && !queued && !disables',
            'skip-armed': 'queued == 1 && !disables',
            'ask-halted': 'queued == 1 && queued_cpu == 2',
            'skip-exception': 'queued == 1 && task.tc_SigRecvd == mask && !(task.tc_Flags & TF_EXCEPT)'}
apple = here.parents[4] / 'arch/aarch64-apple'
route = (apple / 'kernel/wake_route.h').read_text()
routes = {}
for name, old, new, check in [
    ('move-observer', 'mode==AROS_ROUTE_IDLE && idle', 'mode==AROS_ROUTE_OBSERVE && idle', 'queued_cpu==4 && r->busy_to_idle==1'),
    ('forget-locality', '(unsigned)last<32 &&', '0 && (unsigned)last<32 &&', 'queued_cpu==6 && r->chosen[6]==1'),
    ('no-rotation', '__atomic_fetch_add(&tickets[allowed&255],1,__ATOMIC_RELAXED)', '0U', 'hits[i]==100'),
    ('ignore-stopped', ' & AROSAppleSMPOnlineMask()', ' | (AROSAppleSMPOnlineMask() & 0)', 'queued_cpu==5 && r->chosen[2]==0 && r->chosen[4]==2')]:
    assert route.count(old) == 1
    routes[name] = route.replace(old, new)
    variants[name], callbacks[name], expected[name] = body, callback, check
variants['generic'], callbacks['generic'] = body, callback
rows = []
for name, tested in variants.items():
    file = args.output / (name + '.c')
    file.write_text(template.replace('@CALLBACK@', callbacks[name]).replace('@SIGNAL@', tested)
                    .replace('@ROUTE@', routes.get(name, route)).replace('@WAKE@', wake))
    binary = file.with_suffix('')
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-parameter', '-Wno-unused-variable',
                    '-I'+str(apple / 'include'), *(['-DGENERIC_HOST'] if name == 'generic' else []),
                    '-fsanitize=address,undefined', '-g', str(file), '-o', str(binary)],
                   check=True, timeout=30)
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
    file.with_suffix('.log').write_text(result.stdout + result.stderr)
    rows.append({'variant': name, 'exit': result.returncode})
    if name in ('production', 'generic'):
        assert result.returncode == 0, result.stdout + result.stderr
    else:
        assert result.returncode != 0 and expected[name] in result.stderr, (name, result.stderr)
record = {'result': 'PASS', 'checks': rows,
          'routing_sha256': hashlib.sha256(route.encode()).hexdigest(),
          'source_sha256': hashlib.sha256(source.encode()).hexdigest(),
          'scope': 'Actual Signal, signal_Forward, signal_hook and wake notes, deterministic delayed IPI queue and Exec mocks; ASan/UBSan, no real inter-CPU/IRQ/guest scheduling proof'}
(args.output / 'result.json').write_text(json.dumps(record, indent=2) + '\n')
print('signal-delivery PASS:', rows)
