#!/usr/bin/env python3
"""Summarize an a2test TCP capture and produce the existing a2prof artifacts."""

import argparse
import csv
import json
import math
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parent.parent
LISTING = ROOT / 'third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt'
LISTING_LINE = re.compile(
    r'\b(Code|Empty|Data)\s*\|.*\|\s*00/([0-9A-F]{4})\s*(?::[^|]*)?\|\s*([A-Za-z][A-Za-z0-9_]*)\s')


def distribution(xs):
    if not xs:
        return {'count': 0}
    xs = sorted(x * 1000 for x in xs)
    return {'count': len(xs), **{
        name: round(xs[math.ceil(q * len(xs)) - 1], 3)
        for name, q in [('median', .5), ('p95', .95), ('p99', .99), ('max', 1)]
    }}


def read_events(path):
    with path.open() as f:
        for row in csv.DictReader(f, delimiter='\t'):
            yield (float(row['emulated_seconds']), row['event'],
                   *(int(row[k], 16) for k in ('address', 'value', 'bank', 'pc')))


def durations(events, name):
    start, current = None, 0
    for time, event, _, val, _, _ in events:
        if event == name and val != current:
            if current:
                yield time - start
            start, current = time, val


def probe_timeline(events, wait_base):
    by_pid = {}
    complete = []
    for time, event, addr, val, bank, pc in events:
        if event == 'mark' and val == 205:
            by_pid[bank] = {'begin': time, 'blocks': [], 'wakes': [], 'dispatches': []}
        if event == 'wait' and (sample := by_pid.get(addr - wait_base)):
            if val == 0xB0:
                sample['blocks'].append(time)
            elif val == 0:
                sample['wakes'].append(time)
        if event == 'pid' and (sample := by_pid.get(val)):
            sample['dispatches'].append(time)
        if event == 'mark' and val == 206 and (sample := by_pid.pop(bank, None)):
            sample.update(end=time, bank=bank)
            complete.append(sample)
    return complete


def analyze_timeline(path, wait_base):
    with (path.parent / 'result.json').open() as f:
        result = json.load(f)
    raw_marks = result['marks']
    begin = next((t for v, t in raw_marks if v == 201), 0)
    end = next((t for v, t in raw_marks if v == 202 and t > begin), math.inf)
    events = list(read_events(path))
    samples = probe_timeline(events, wait_base)
    tick_times = [t for t, event, *_ in events if event == 'tick']
    if len(tick_times) < 2 or not samples:
        raise ValueError(f'{path}: missing timer or probe events, verify watch addresses against the image')
    runq = []
    without_dispatch = 0
    for sample in samples:
        dispatch = sample['dispatches']
        for wake in sample['wakes']:
            if next_dispatch := next((t for t in dispatch if t > wake), None):
                runq.append(next_dispatch - wake)
            else:
                without_dispatch += 1
    longest = []
    for s in sorted(samples, key=lambda s: s['end'] - s['begin'], reverse=True)[:8]:
        interval = [e for e in events if s['begin'] <= e[0] <= s['end']]
        calls = [e[3] for e in interval if e[1] == 'call']
        previous = next((e[3] for e in reversed(events) if e[1] == 'call' and e[0] < s['begin']), None)
        longest.append({**s, 'duration_ms': (s['end'] - s['begin']) * 1000,
                        'ticks': sum(e[1] == 'tick' for e in interval),
                        'scheduled_pids': list(dict.fromkeys(e[3] for e in interval if e[1] == 'pid')),
                        'last_syscall_before_sample': previous,
                        'syscalls_in_sample': list(dict.fromkeys(calls)),
                        'no_switch_writes': sum(e[1] == 'noswitch' for e in interval)})
    acia = [e for e in events if e[1] == 'acia' and begin <= e[0] <= end]
    ring = [e[3] for e in events if e[1] == 'ring']
    run_ring = [e[3] for e in events if e[1] == 'ring' and begin <= e[0] <= end]
    return {
        'probe_runnable_to_dispatch_ms': distribution(runq),
        'wakes_without_matched_dispatch': without_dispatch,
        'probe_sleep_to_return_during_transfer_ms': distribution([
            s['end'] - s['begin'] for s in samples if begin <= s['begin'] and s['end'] <= end]),
        'probe_longest_samples': longest,
        'serviced_timer_interval_ms': distribution([b - a for a, b in zip(tick_times, tick_times[1:])]),
        'nonpreemptible_bracket_ms': distribution(list(durations(events, 'noswitch'))),
        'ssc_owner_or_reservation_ms': distribution(list(durations(events, 'lock'))),
        'ssc_guest_data_writes_during_transfer': len(acia),
        'ssc_credits_during_transfer': sum(e[3] == 0x16 for e in acia),
        'ssc_rx_ring_enqueues_during_transfer': sum(b > a for a, b in zip([0] + run_ring, run_ring)),
        'ssc_ring_peak_after_first_probe': max(ring, default=None),
    }


def kernel_symbols(listing):
    with listing.open() as f:
        for line in f:
            if (m := LISTING_LINE.search(line)) and m[3] == m[3].upper():
                kind, addr, name = m.groups()
                yield kind, int(addr, 16), name


def watch_spec(listing, wait_base):
    symbols = {name: addr for kind, addr, name in kernel_symbols(listing) if kind == 'Data'}
    fields = [('pid', 'K_CURPID'), ('call', 'K_CALLNUM'), ('noswitch', 'K_NOSWITCH'), ('tick', 'K_VBL_TICKS'),
              ('lock', 'NET_LOCKPID'), ('ring', 'SER_BYTES')]
    return ','.join([f'wait:{wait_base:04x}:30', 'acia:c0a8:1',
                     *(f'{label}:{symbols[sym]:04x}:1' for label, sym in fields)])


def label_kernel(listing, directory):
    labels = {'main': {0x100: 'COPYIN_ENTRY', 0x140: 'COPYOUT_ENTRY'}, 'lc.b2.main': {}}
    for kind, addr, name in kernel_symbols(listing):
        if kind != 'Data':
            context = 'main' if addr < 0xC000 else 'lc.b2.main'
            labels[context].setdefault(addr, name)
    args = []
    for context, symbols in labels.items():
        path = directory / (context + '.lbl')
        path.write_text(''.join(f'al 00{addr:04X} .{name}\n' for addr, name in symbols.items()))
        args += ['-sym', f'{context}={path}']
    return args


def profile(capture, listing, native):
    # The stock rules would classify the maux main-memory kernel as app.
    idle = next(addr for _, addr, name in kernel_symbols(listing) if name == 'IDLE_PROC')
    rules = [
        {'class': 'idle', 'ctx': 'aux.b02', 'lo': idle, 'hi': idle + 1},
        {'class': 'application', 'ctx': 'aux.'},
        {'class': 'kernel', 'ctx': 'main'},
        {'class': 'kernel', 'ctx': 'lc.b2.main', 'lo': 0xD400, 'hi': 0xDFFF, 'symbolized': True},
        {'class': 'kernel', 'ctx': 'lc.', 'lo': 0xFF00, 'hi': 0xFFFF},
        {'class': 'prodos', 'ctx': 'lc.'},
        {'class': 'smartport', 'ctx': 'slot7'},
        {'class': 'smartport', 'ctx': 'c8.slot7'},
        {'class': 'firmware', 'ctx': 'rom'},
        {'class': 'firmware', 'ctx': 'intcx'},
        {'class': 'peripheral', 'ctx': 'slot'},
        {'class': 'peripheral', 'ctx': 'c8.'},
    ]
    rule_path = capture / 'rules.json'
    rule_path.write_text(json.dumps(rules, indent=2) + '\n')
    summary = capture / 'profile.json'
    args = label_kernel(listing, capture)
    for sym in native:
        args += ['-sym', sym]
    subprocess.run([str(ROOT / 'build/tools/a2prof'), *args, '-rules', str(rule_path),
                    '-trace', str(capture / 'network.trace'), '-json', str(summary),
                    '-pprof', str(capture / 'profile.pb.gz'), '-annotate', str(capture / 'annotated.txt')],
                   check=True)
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', nargs='?', type=Path)
    parser.add_argument('--listing', type=Path, default=LISTING)
    parser.add_argument('--wait-base', type=lambda s: int(s, 16), default=0xEF2)
    parser.add_argument('--native', action='append', default=[], help='a2prof ctx=labels or ctx=ELF (repeatable)')
    parser.add_argument('--watch', action='store_true', help='print A2_TIMELINE for this play kernel')
    parser.add_argument('--max-irq-percent', type=float, help='limit IRQ share in a matched profile window')
    parser.add_argument('--max-ring', type=int, help='limit observed SSC ring occupancy')
    a = parser.parse_args()
    if a.watch:
        print(watch_spec(a.listing, a.wait_base))
        return
    if a.capture is None:
        parser.error('capture is required unless --watch is used')
    timeline = a.capture / 'timeline.tsv'
    if timeline.exists():
        summary = analyze_timeline(timeline, a.wait_base)
        path = a.capture / 'scheduler.json'
        path.write_text(json.dumps(summary, indent=2) + '\n')
        print(path)
        peak = summary['ssc_ring_peak_after_first_probe']
        if a.max_ring is not None and (peak is None or peak > a.max_ring):
            parser.exit(1, f'SSC ring high water {peak}, limit {a.max_ring}\n')
    elif a.max_ring is not None:
        parser.error('--max-ring requires a timeline with the ring watch')
    if (a.capture / 'network.trace').exists():
        path = profile(a.capture, a.listing, a.native)
        print(path)
        if a.max_irq_percent is not None:
            summary = json.loads(path.read_text())
            irq = summary['by_class'].get('irq', {}).get('Cycles', 0)
            share = 100 * irq / summary['cycles']
            if irq == 0 or share > a.max_irq_percent:
                parser.exit(1, f'IRQ cycle share {share:.3f}%, limit {a.max_irq_percent}%\n')
    elif a.max_irq_percent is not None:
        parser.error('--max-irq-percent requires an instruction trace')


if __name__ == '__main__':
    main()
