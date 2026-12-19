#!/usr/bin/env python3
"""VFS READ throughput from an emu-run timeline (A2-609/A2-614).

Usage: vfs-throughput.py TIMELINE[.gz] [--lbl build/maux-vfs/vfsmaux.lbl] [--size 204800]

Needs A2_TIMELINE=STK:0140:C0,OP:1009:1 (plus A2_TIMELINE_BOOT=1). A downcall
runs from VRES's $107D clear of VREQ (start) to the bank-04 write of VREQ[0]
at $1093 (end); the opcode store is at $1083. A SmartPort block call is the
one STK write by sp_go's php, located from the VRES .lbl (sp_entry - 4 is not
stable, so pass --sp-php when the label file is not at hand).
Reproduces A2-603's published 1427 B/s from its big/timeline.tsv.gz.
"""
import argparse, gzip, statistics

CLK = 1021800
ap = argparse.ArgumentParser()
ap.add_argument('timeline')
ap.add_argument('--sp-php', default='1285', help='pc of the sp_go php (hex); A2-603/A2-609 $1285, A2-614 $1289')
ap.add_argument('--size', type=int, default=204800)
a = ap.parse_args()
path = a.timeline
SP = a.sp_php.lower().lstrip('$')
op = gzip.open(path, 'rt') if path.endswith('.gz') else open(path)
calls, cur, sp = [], None, 0
for line in op:
    f = line.rstrip('\n').split('\t')
    if len(f) < 6 or f[1] not in ('OP', 'STK'):
        continue
    t, ev, val, bank, pc = float(f[0]), f[1], f[3], f[4], f[5].lower()
    if ev == 'STK':
        if cur is not None and pc == SP:
            cur['sp'] += 1
        continue
    if pc == '107d':
        cur = {'t0': t, 'op': None, 'sp': 0}
    elif pc == '1083' and cur is not None:
        cur['op'] = val
    elif pc == '1093' and bank == '04' and cur is not None:
        cur['t1'] = t
        calls.append(cur)
        cur = None
reads = [c for c in calls if c['op'] == '03']
dur = [(c['t1'] - c['t0']) * CLK for c in reads]
gaps = [(b['t0'] - a['t1']) * CLK for a, b in zip(reads, reads[1:])]
wall = reads[-1]['t1'] - reads[0]['t0']
spn = sum(c['sp'] for c in reads)
print(f"timeline: {path}")
print(f"downcalls: {len(calls)} total, {len(reads)} READ")
print(f"SmartPort block calls in READ downcalls: {spn} ({spn/len(reads):.2f} per READ)")
print(f"read-loop wall (first READ start .. last READ end): {wall:.2f} s = {wall*CLK:,.0f} cycles")
print(f"throughput: {a.size/wall:.0f} B/s; cycles per READ chunk: {wall*CLK/len(reads):,.0f}")
print(f"per READ downcall: median {statistics.median(dur):,.0f} mean {statistics.mean(dur):,.0f} max {max(dur):,.0f} cycles")
print(f"between READ downcalls: median {statistics.median(gaps):,.0f} cycles")
print(f"time inside READ downcalls: {sum(dur)/(wall*CLK)*100:.1f}%")
