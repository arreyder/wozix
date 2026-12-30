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

A function that calls itself costs one frame per level, which a largest-single-
frame rule cannot see. RECURSIVE names those (fsck's fc_walk, one level per
directory): the gate adds main and the frames above it, (depth cap + 1) frames of
the recursive function and HEADROOM, with the cap read from the #define in the
tool's source, and requires the sum to fit the room (A2-924).

A2-1480: the link script also computes __heap_default_limit =
__stack - 0x800 - __heap_start as a *size*. A tool whose statics end inside the
2 KiB soft-stack reserve (__heap_start > __stack - 0x800) gets a negative size,
which the 16-bit link symbol stores wrapped (a2xterm at A2-1470's head:
__heap_start $BC8C, __stack $BF00 -> $FA74): malloc then believes the heap may
grow into the soft stack. The gate fails that layout when the tool's own source
allocates (malloc/calloc/realloc/strdup/getline/asprintf...); a wrap on a tool
that never allocates is reported as a note (httpd, nc and today's a2xterm image
sit under the reserve line) because no allocation can reach it.

  python3 -I -B scripts/check-tool-stack.py [--self-test] [ELF ...]

--self-test (or --selftest) runs the deterministic fixture assertions -- the
frame and recursion decoders, the heap-limit wrap ($BC8C/$BF00 -> $FA74) and the
acceptance of a clean symbol map -- and, with no ELF arguments, exits after them.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADROOM = 256
STACK_RESERVE = 0x800   # link.ld: the heap stops 2 KiB below __stack
# Minimum spare bytes *after* HEADROOM. Preserve the gains from reusing
# the row/table and config/status buffers, allowing small link-size shifts.
MIN_SPARE = {'iotop': 15500, 'netd': 1300, 'pppnetd': 1800}
MAX_FRAME = {'iotop': 2600, 'netd': 550, 'nslookup': 2400}
# tool -> why it is allowed to stay over. Empty since A2-924 fixed the last two
# (fsck, httpget) the gate found in A2-922. An entry prints on every run so it
# cannot be forgotten, and a tool over the line that is not listed stops the gate.
# Fixing one means taking its frame (or its statics) down, as netd's, fsck's and
# httpget's were: remove the entry in the same commit.
EXCEPT = {}

# tool -> (recursive function, source file, #define holding its depth cap,
#          frames that sit above the first level of the recursion)
RECURSIVE = {
    'fsck': ('fc_walk', 'apps/maux/fsck.c', 'FSCK_MAX_DEPTH', ('main', 'fsck_run')),
}


def tools_dir():
    return ROOT / 'build/bin/maux-llvm'


def shipped_tools():
    """The workstation image's tool set (A2-1519).

    build-direct-workstation-image.sh stages exactly the playground card's
    TOOLS plus its CLASSIC list, but build/bin/maux-llvm can also hold ELFs
    from playground/test builds (e.g. chello, which the card EXCLUDEs).
    Counting every *.bin.elf made the gate's tool count depend on staging
    history (125 vs 126 on the same commit); the gate must count the shipped
    set and name anything it ignores."""
    try:
        card = (ROOT / 'scripts/build-playground-card.sh').read_text()
        image = (ROOT / 'scripts/build-direct-workstation-image.sh').read_text()
    except OSError:
        return None
    m = re.search(r'^TOOLS="(.*)"$', card, re.M)
    if not m:
        return None
    tools = set(m.group(1).split())
    n = re.search(r'^CLASSIC="(.*)"$', image, re.M)
    if n:
        tools |= set(n.group(1).split())
    return tools or None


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


def symbols_of(elf):
    nm = subprocess.run([llvm('llvm-nm'), str(elf)], capture_output=True, text=True).stdout
    sym = {}
    for l in nm.splitlines():
        p = l.split()
        if len(p) == 3 and p[2] in ('__heap_start', '__stack'):
            sym[p[2]] = int(p[0], 16)
    return sym if len(sym) == 2 else None


def heap_limit(heap_start, stack):
    """(limit, wrapped): the link script's __heap_default_limit, 16-bit.

    link.ld defines it as __stack - 0x800 - __heap_start -- a *size*. When the
    statics end inside the 2 KiB soft-stack reserve the expression is negative
    and the 16-bit symbol stores the two's complement (a2xterm at A2-1470's
    head: $BF00 - $800 - $BC8C -> $FA74), i.e. a ~64 KiB heap that runs into
    the soft stack."""
    raw = stack - STACK_RESERVE - heap_start
    return raw & 0xFFFF, raw < 0


# A2-1643: fopen/fdopen/popen/tmpfile allocate the FILE and its buffer from
# the heap -- inetd's boot-time fopen failed on a wrapped limit that this
# gate had called inert, and port 23 never listened.
ALLOC_CALL = re.compile(r'\b(malloc|calloc|realloc|strdup|strndup|getline|'
                        r'getdelim|asprintf|vasprintf|fopen|fdopen|popen|'
                        r'tmpfile)\s*\(')


def alloc_calls(text):
    """Allocating calls in a tool's own source (comments stripped)."""
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    text = re.sub(r'//[^\n]*', ' ', text)
    return sorted(set(ALLOC_CALL.findall(text)))


def alloc_source(name, elf):
    if elf.parent.name == 'ports':
        src = ROOT / 'build/ports/sbase/src' / (name + '.c')
    else:
        src = ROOT / 'apps/maux' / (name + '.c')
    try:
        return src.read_text(errors='replace')
    except OSError:
        return None


# Tools whose heap wrap is a known, tracked defect: reported on every run as
# a KNOWN DEFECT note instead of failing the gate. Keep this list short and
# delete an entry the moment its tool stops allocating. (A2-1785 deleted
# 'jq': A2-1770 left its file path on stdio, whose pull-in wrapped the limit
# and broke `jq FILTER FILE`; the raw open/read fix both unwrapped it --
# __heap_start $C6E7 -> $A26E, limit 0x1492 -- and removed the last allocator.)
KNOWN_ALLOC_WRAP = {}


def heap_gate(name, heap_start, stack, alloc_text):
    """(ok, message) for the wrapped __heap_default_limit (A2-1480).

    The wrap is a hard failure where the tool itself allocates: its malloc
    would grow the heap through the soft stack into $C000+ I/O. Where the tool
    never allocates the wrap is inert (no reachable consumer of the limit), so
    it is reported as a note instead of failing the tools that sit under the
    reserve line today (httpd, nc, a2xterm).
    """
    limit, wrapped = heap_limit(heap_start, stack)
    if not wrapped:
        return True, None
    msg = ("__heap_default_limit wraps: __heap_start $%04X is inside the "
           "2 KiB soft-stack reserve ($%04X = __stack $%04X - $800) and the "
           "16-bit limit is $%04X"
           % (heap_start, stack - STACK_RESERVE, stack, limit))
    hits = alloc_calls(alloc_text) if alloc_text is not None else []
    if hits and name in KNOWN_ALLOC_WRAP:
        return True, (msg + " -- KNOWN DEFECT (%s): the tool allocates (%s); %s"
                      % (KNOWN_ALLOC_WRAP[name][0], ", ".join(hits), KNOWN_ALLOC_WRAP[name][1]))
    if hits:
        return False, (msg + " and the tool allocates (%s): malloc would grow "
                       "the heap into the soft stack" % ", ".join(hits))
    return True, msg + "; the tool's own source never allocates, so the wrap is inert"


def check(elf):
    sym = symbols_of(elf)
    if sym is None:
        return None
    room = sym['__stack'] - sym['__heap_start']
    dis = subprocess.run([llvm('llvm-objdump'), '-d', '--no-show-raw-insn', str(elf)],
                         capture_output=True, text=True).stdout
    fr = parse(dis)
    worst = max(fr.items(), key=lambda kv: kv[1]) if fr else ('-', 0)
    return room, worst, fr, sym


def depth_cap(src_text, define):
    m = re.search(r'^[ \t]*#[ \t]*define[ \t]+%s[ \t]+(\d+)' % re.escape(define), src_text, re.M)
    return int(m.group(1)) if m else None


def recursion_need(frames, rec, cap, above):
    """Bytes of soft stack a recursion of cap+1 levels needs, or None when a frame
    the sum depends on is not in the ELF (the gate must not pass on a guess)."""
    chain = [frames.get(f) for f in above]
    if rec not in frames or any(c is None for c in chain):
        return None
    return sum(chain) + (cap + 1) * frames[rec] + HEADROOM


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
    assert depth_cap("#define FSCK_MAX_DEPTH 16\n", "FSCK_MAX_DEPTH") == 16
    assert depth_cap("  #  define FSCK_MAX_DEPTH 7 /* c */\n", "FSCK_MAX_DEPTH") == 7
    assert depth_cap("// #define FSCK_MAX_DEPTH 16\n", "FSCK_MAX_DEPTH") is None
    assert depth_cap("#define OTHER 16\n", "FSCK_MAX_DEPTH") is None
    fr = {'main': 91, 'fsck_run': 105, 'fc_walk': 244}
    assert recursion_need(fr, 'fc_walk', 16, ('main', 'fsck_run')) == 91 + 105 + 17 * 244 + HEADROOM
    assert recursion_need(fr, 'fc_walk', 32, ('main', 'fsck_run')) > 8000
    assert recursion_need({'main': 91}, 'fc_walk', 16, ('main',)) is None
    assert recursion_need(fr, 'fc_walk', 16, ('main', 'gone')) is None
    # A2-1480: the heap-limit wrap fixture -- a2xterm at A2-1470's head.
    assert heap_limit(0xBC8C, 0xBF00) == (0xFA74, True), heap_limit(0xBC8C, 0xBF00)
    assert heap_limit(0xB700, 0xBF00) == (0x0000, False)   # exactly on the reserve line
    assert heap_limit(0xA800, 0xBF00) == (0x0F00, False)   # healthy room
    ok, why = heap_gate('a2xterm', 0xBC8C, 0xBF00, 'p = malloc(4);')
    assert not ok and all(t in why for t in ('$BC8C', '$BF00', '$FA74', 'malloc')), why
    ok, why = heap_gate('nc', 0xBC8C, 0xBF00, 'int main(void) { return 0; }')
    assert ok and '$FA74' in why and 'inert' in why, why
    assert heap_gate('clean', 0xA800, 0xBF00, 'p = malloc(4);') == (True, None)
    assert alloc_calls('/* malloc(1) */ // calloc(2)\n p = strdup("x");') == ['strdup']
    print("check-tool-stack: selftest PASS (adc/sbc prologues decode; recursion sum and cap parse; "
          "heap-limit wrap $BC8C/$BF00 -> $FA74 rejected, clean map accepted)")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if '--selftest' in sys.argv or '--self-test' in sys.argv:
        selftest()
        if not args:
            return 0          # self-contained: deterministic on any host
    elfs = [Path(a) for a in args] or sorted(tools_dir().glob('*.bin.elf'))
    ignored = []
    if not args:
        shipped = shipped_tools()
        if shipped:
            kept = []
            for e in elfs:
                (kept if e.name[:-len('.bin.elf')] in shipped else ignored).append(e)
            elfs = kept
            for e in ignored:
                print("  note: ignored %s: not in the shipped workstation "
                      "tool set (staging artifact)" % e.name)
    if not elfs:
        print("check-tool-stack: no tool ELFs under build/bin/maux-llvm (build first)")
        return 1
    bad = 0
    n = 0
    tight = []
    for elf in elfs:
        r = check(elf)
        if r is None:
            if args:
                print("check-tool-stack: FAIL %s: missing heap/stack symbols" % elf)
                bad += 1
            continue
        n += 1
        room, (fn, size), frames, sym = r
        name = elf.name.replace('.bin.elf', '')
        ok, why = heap_gate(name, sym['__heap_start'], sym['__stack'], alloc_source(name, elf))
        if not ok:
            bad += 1
            print("check-tool-stack: FAIL %s: %s" % (name, why))
            continue
        if why:
            print("  note: %-10s %s" % (name, why))
        need = size + HEADROOM
        if name in RECURSIVE:
            rec, src, define, above = RECURSIVE[name]
            cap = depth_cap((ROOT / src).read_text(), define)
            rneed = recursion_need(frames, rec, cap, above) if cap is not None else None
            if rneed is None:
                bad += 1
                print("check-tool-stack: FAIL %s: cannot size the %s recursion (%s in %s, frames %s)"
                      % (name, rec, define, src, ", ".join(above + (rec,))))
                continue
            if rneed > room:
                bad += 1
                print("check-tool-stack: FAIL %s: %s recurses %d levels (%s=%d) at %d bytes a level: "
                      "%d bytes needed with the frames above it and %d headroom, %d bytes of room"
                      % (name, rec, cap + 1, define, cap, frames[rec], rneed, HEADROOM, room))
                continue
            print("  recursion: %-10s %s x%d at %d B + %s = %d, %d to spare in room %d"
                  % (name, rec, cap + 1, frames[rec],
                     "+".join(str(frames[f]) for f in above), rneed, room - rneed, room))
            need = max(need, rneed)
        if need > room:
            if name in EXCEPT:
                print("check-tool-stack: KNOWN-OVER %s: %s" % (name, EXCEPT[name]))
                continue
            bad += 1
            print("check-tool-stack: FAIL %s: %s allocates %d bytes of soft stack, %d bytes of room "
                  "between __heap_start and $BF00 (+%d headroom wanted)" % (name, fn, size, room, HEADROOM))
        elif name in MAX_FRAME and size > MAX_FRAME[name]:
            bad += 1
            print("check-tool-stack: FAIL %s: %s frame is %d bytes, maximum %d"
                  % (name, fn, size, MAX_FRAME[name]))
        elif room - need < MIN_SPARE.get(name, 0):
            bad += 1
            print("check-tool-stack: FAIL %s: %d spare after %d headroom, minimum %d"
                  % (name, room - need, HEADROOM, MIN_SPARE[name]))
        else:
            tight.append((room - need, name, fn, size, room))
    tight.sort()
    for slack, name, fn, size, room in tight[:3]:
        print("  tightest: %-10s frame %5d (%s) in room %5d, %d to spare" % (name, size, fn, room, slack))
    if bad:
        return 1
    print("check-tool-stack: PASS (%d tools: the largest soft-stack frame plus %d bytes fits the room%s)"
          % (n, HEADROOM, ("; ignored %d staging artifact(s) outside the shipped tool set"
                           % len(ignored)) if ignored else ""))
    return 0


if __name__ == '__main__':
    sys.exit(main())
