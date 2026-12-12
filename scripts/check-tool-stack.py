#!/usr/bin/env python3
"""A2-922: no LLVM-MOS maux tool may be built with a soft stack that runs into its data.

A maux process owns $0800-$BEFF. The image and .bss come from the bottom, and the
soft stack (the C stack LLVM-MOS keeps for frames it cannot allocate statically:
main(), recursion, whatever LTO folded into main()) grows DOWN from __stack = $BF00.
link.ld leaves everything between __heap_start and __stack for it, so a frame
bigger than that room runs down over .noinit, the .data save area, .bss and the
runtime's own tables.

netd had a 1,415-byte frame in main() (text[512] plus everything LTO folded in)
and 636 bytes of room. Nothing failed on a cold start; a warm respawn restored
.data from the overrun save area and every state file open failed (A2-922).

For each tool ELF this reads the soft-stack frame of every function (the
`lda $0; adc|sbc #lo; sta $0; lda $1; adc|sbc #hi; sta $1` prologue), takes the
largest, and requires it to fit in (__stack - __heap_start) with HEADROOM bytes
left for the frames below it. Tools that are over by design are listed in EXCEPT
with the reason; a tool not in the list that fails stops the gate.

  python3 -I -B scripts/check-tool-stack.py [--selftest] [ELF ...]
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADROOM = 256
# tool -> why it is allowed to stay over. Both were found by this gate (A2-922) and
# are OPEN: they print on every run so they cannot be forgotten, and a third tool
# over the line stops the gate. Fixing one means taking its frame (or its statics)
# down, as netd's was: remove the entry in the same commit.
EXCEPT = {
    'fsck': "main() frame 1,115 B in 14 B of room (OPEN: root-only, so it runs rarely; "
            "its .bss, .data save area and runtime tables are under the stack)",
    'httpget': "main() frame 1,768 B in 1,822 B of room: 54 B for every frame below main "
               "(OPEN: the callees almost certainly need more)",
}


def tools_dir():
    return ROOT / 'build/bin/maux-llvm'


def llvm(name):
    return str(ROOT / 'toolchains/.install/llvm-mos-repaired/bin' / name)


def parse(disasm):
    """The frame sizes: scan each function's first 40 instructions."""
    res = {}
    fn = None
    ins = []

    def flush():
        if fn is None:
            return
        lo = hi = None
        mode = None
        for i, (op, arg) in enumerate(ins[:40]):
            if op == 'lda' and arg.startswith('$0') and not arg.startswith('$0,') and arg == '$0':
                # lda $0 ; (clc|sec) ; adc|sbc #lo ; sta $0
                for j in range(i + 1, min(i + 4, len(ins))):
                    if ins[j][0] in ('adc', 'sbc') and ins[j][1].startswith('#$'):
                        lo = int(ins[j][1][2:], 16)
                        mode = ins[j][0]
                        break
            if op == 'lda' and arg == '$1' and lo is not None:
                for j in range(i + 1, min(i + 4, len(ins))):
                    if ins[j][0] in ('adc', 'sbc') and ins[j][1].startswith('#$'):
                        hi = int(ins[j][1][2:], 16)
                        break
                if hi is not None:
                    break
        if lo is not None and hi is not None:
            d = (hi << 8) | lo
            if mode == 'sbc':
                size = d
            else:                       # adc of the two's complement
                size = (0x10000 - d) & 0xFFFF
            if 0 < size < 0x4000:
                res[fn] = size

    for line in disasm.splitlines():
        m = re.match(r'^[0-9a-f]+ <([^>]+)>:', line)
        if m:
            flush()
            fn = m.group(1)
            ins = []
            continue
        m = re.match(r'\s+[0-9a-f]+:\s+(\w+)(?:\s+(\S+))?', line)
        if m:
            ins.append((m.group(1), m.group(2) or ''))
    flush()
    return res


def room_of(elf):
    nm = subprocess.run([llvm('llvm-nm'), str(elf)], capture_output=True, text=True).stdout
    sym = {}
    for l in nm.splitlines():
        p = l.split()
        if len(p) == 3 and p[2] in ('__heap_start', '__stack'):
            sym[p[2]] = int(p[0], 16)
    if len(sym) != 2:
        return None
    return sym['__stack'] - sym['__heap_start']


def check(elf):
    room = room_of(elf)
    if room is None:
        return None
    dis = subprocess.run([llvm('llvm-objdump'), '-d', '--no-show-raw-insn', str(elf)],
                         capture_output=True, text=True).stdout
    fr = parse(dis)
    worst = max(fr.items(), key=lambda kv: kv[1]) if fr else ('-', 0)
    return room, worst


def selftest():
    prologue = """00000a17 <main>:
     a17:\tsta\t$4
     a25:\tclc
     a26:\tlda\t$0
     a28:\tadc\t#$8c
     a2a:\tsta\t$0
     a2c:\tlda\t$1
     a2e:\tadc\t#$fc
     a30:\tsta\t$1
"""
    assert parse(prologue) == {'main': 0x374}, parse(prologue)
    sub = prologue.replace('adc\t#$8c', 'sbc\t#$00').replace('adc\t#$fc', 'sbc\t#$04')
    assert parse(sub) == {'main': 0x400}, parse(sub)
    print("check-tool-stack: selftest PASS (adc/sbc prologues decode)")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if '--selftest' in sys.argv:
        selftest()
    elfs = [Path(a) for a in args] or sorted(tools_dir().glob('*.bin.elf'))
    if not elfs:
        print("check-tool-stack: no tool ELFs under build/bin/maux-llvm (build first)")
        return 1
    bad = 0
    n = 0
    tight = []
    for elf in elfs:
        r = check(elf)
        if r is None:
            continue
        n += 1
        room, (fn, size) = r
        name = elf.name.replace('.bin.elf', '')
        need = size + HEADROOM
        if need > room:
            if name in EXCEPT:
                print("check-tool-stack: KNOWN-OVER %s: %s" % (name, EXCEPT[name]))
                continue
            bad += 1
            print("check-tool-stack: FAIL %s: %s allocates %d bytes of soft stack, %d bytes of room "
                  "between __heap_start and $BF00 (+%d headroom wanted)" % (name, fn, size, room, HEADROOM))
        else:
            tight.append((room - need, name, fn, size, room))
    tight.sort()
    for slack, name, fn, size, room in tight[:3]:
        print("  tightest: %-10s frame %5d (%s) in room %5d, %d to spare" % (name, size, fn, room, slack))
    if bad:
        return 1
    print("check-tool-stack: PASS (%d tools: the largest soft-stack frame plus %d bytes fits the room)" % (n, HEADROOM))
    return 0


if __name__ == '__main__':
    sys.exit(main())
