#!/usr/bin/env python3
"""Generate the same unrolled 65C02 switch for ca65 and LLVM's assembler."""
import os
from pathlib import Path
import re
import shutil
import subprocess

OUT = Path('build/reentrancy')
LLVM = Path('toolchains/.install/llvm-mos-repaired/bin')


def assembly(mos):
    # Reserve $0601 for the parked hardware SP in this standalone fixture.
    sp = 0 if mos else 0x80
    regs = list(range(20, 32) if mos else range(0x94, 0x9a))
    saved = [sp, sp + 1] + regs
    prefix = '' if mos else '_'
    lines = ['.text' if mos else '.code']
    emit = lines.append
    for sym in ('launch', 'checked_yield', 'stop_probe', 'swap_context'):
        emit(('.globl ' if mos else '.export ') + prefix + sym)
    if not mos:
        emit('.import _tops, _first, _second')
    emit(f'{prefix}stop_probe:')
    emit('jmp $0700')
    emit(f'{prefix}launch:')
    emit('sei')
    # Start the peer via RTS. Its hardware stack ends at $017f.
    for addr, part in [(0x17f, '>'), (0x17e, '<')]:
        emit(f'lda #{part}({prefix}second-1)')
        emit(f'sta ${addr:x}')
    for offset in range(len(saved)):
        if offset < 2:
            emit(f'lda {prefix}tops+{2+offset}')
        else:
            emit('lda #0')
        emit(f'sta ${0x17d-offset:x}')
    emit(f'lda #{0x7d-len(saved)}')
    emit('sta $0601')
    for offset in range(2):
        emit(f'lda {prefix}tops+{offset}')
        emit(f'sta ${sp+offset:02x}')
    emit('ldx #255')
    emit('txs')
    emit(f'jmp {prefix}first')

    # Test wrapper: preserve C's registers, seed each with a fiber-specific
    # value and poison the entire caller-clobbered range.
    emit(f'{prefix}checked_yield:')
    for r in regs:
        emit(f'lda ${r:02x}')
        emit('pha')
    emit('tsx')
    for r in regs:
        emit(f'stx ${r:02x}')
        emit('dex')
    for r in range(sp + 2, regs[0]):
        emit(f'stx ${r:02x}')
    emit(f'jsr {prefix}swap_context')
    emit('tsx')
    for r in regs:
        emit(f'cpx ${r:02x}')
        emit('bne corrupt')
        emit('dex')
    for r in reversed(regs):
        emit('pla')
        emit(f'sta ${r:02x}')
    emit('rts')
    emit('corrupt:')
    emit('jmp $0700')

    # Timed region. Each slot lives on its owner's page-one slice.
    emit(f'{prefix}swap_context:')
    for r in saved:
        emit(f'lda ${r:02x}')
        emit('pha')
    lines.extend(['tsx', 'lda $0601', 'stx $0601', 'tax', 'txs'])
    for r in reversed(saved):
        emit('pla')
        emit(f'sta ${r:02x}')
    emit('rts')
    return '\n'.join(lines) + '\n'


def build(mos):
    name = 'mos' if mos else 'cc'
    binary = OUT / (name + '.bin')
    asm = OUT / (name + '.s')
    asm.write_text(assembly(mos))
    src = OUT / 'probe.c'
    shutil.copyfile('tests/compiler/fibers/probe.c', src)
    if mos:
        cmd = ['sdk/maux/bin/mos-maux-clang', '-Os', '-freentrant',
               '-fno-static-stack', '-fno-lto']
    else:
        cmd = ['sdk/maux/bin/maux-cl65', '-Oirs', '-Ln', OUT / 'cc.lbl']
    subprocess.run([*cmd, '-o', binary, src, asm], check=True)
    if mos:
        nm = subprocess.check_output([LLVM / 'llvm-nm', str(binary) + '.elf'], text=True)
        symbols = {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', nm, re.M)}
        expected = {'__rc%d' % i: i for i in range(32)}
    else:
        labels = (OUT / 'cc.lbl').read_text()
        symbols = {k: int(v, 16) for v, k in re.findall(r'^al (\w+) [.](\w+)$', labels, re.M)}
        expected = dict(c_sp=128, sreg=130, regsave=132, ptr1=136, ptr2=138,
                        ptr3=140, ptr4=142, tmp1=144, tmp2=145, tmp3=146,
                        tmp4=147, regbank=148)
    for key, addr in expected.items():
        if symbols.get(key) != addr:
            raise SystemExit(f'{name}: {key} expected {addr}, got {symbols.get(key)}')
    return binary, symbols['swap_context' if mos else '_swap_context']


def measure(mos):
    binary, switch = build(mos)
    trace = binary.with_suffix('.trace')
    with trace.open('w') as out:
        subprocess.run([os.getenv('A2EMU65', '../tools/a2emu65'),
                        '--load', f'main:0x800:{binary}', '--pc', '0x800',
                        '--halt-pc', '0x700', '--max-cycles', '3000000',
                        '--dump', 'main:0x600:1', '--trace'], stdout=out, check=True)
    timings = []
    start = None
    previous = ''
    active = None
    low = [255, 127]
    halt = success = False
    with trace.open() as lines:
        for line in lines:
            halt |= line.startswith('HALT=HALT_PC ')
            success |= line.strip() == 'main:$0600: AA'
            if '  $' not in line:
                continue
            cycle, pc, op = line.split()[:3]
            if previous == 'txs':
                active = 0 if active is None else 1 - active
            if active is not None:
                s = int(line.split('SP=')[1][:2], 16)
                if (s < 128) != bool(active):
                    raise SystemExit(f'hardware stack crossed slice: {line}')
                low[active] = min(low[active], s)
            if int(pc[1:], 16) == switch:
                if previous != 'jsr':
                    raise SystemExit('expected direct JSR')
                start = last_cycle
            if start is not None and previous == 'rts':
                timings.append(int(cycle) - start)
                start = None
            last_cycle = int(cycle)
            previous = op
    expected = 208 if mos else 130
    if not (success and halt and timings == [expected] * 65):
        raise SystemExit(f'{binary}: {len(timings)} switches {set(timings)}, see {trace}')
    print(f'{binary}: PASS 65 switches x {expected} cycles including JSR/RTS, '
          f'lowest S ${low[0]:02x}/${low[1]:02x}')


if __name__ == '__main__':
    OUT.mkdir(parents=True, exist_ok=True)
    measure(False)
    measure(True)
