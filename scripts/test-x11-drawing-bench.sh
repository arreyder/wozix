#!/usr/bin/env bash
# Compile the same benchmark with the current sources or a baseline Git ref.
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/lib/stage-preflight.sh
stage_preflight_env "$PWD"
L="$STAGE_TOOLCHAINS/llvm-mos-repaired/bin"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
files=(apps/maux/a2xterm.c apps/maux/a2xterm_core.h apps/maux/pty_relay_core.h
       sdk/maux/common/net.c sdk/maux/common/internal.h sdk/maux/common/net_window.h
       os/maux/x11/x11_client.c os/maux/x11/x11_client.h
       os/maux/x11/x11_proto.c os/maux/x11/x11_proto.h)
DEFS=()
# crc16() is in assembly since A2-1030; an older baseline ref has no such file.
asm=sdk/maux/llvm-mos/crc16.s
if [ "$#" -eq 0 ] || { [ "$#" -eq 1 ] && git cat-file -e "$1:$asm" 2>/dev/null; }; then
    files+=("$asm")
fi
# A2-1556: a2xterm.c includes the shared help header (A2-1546), so the
# copied tree needs it too; older baseline refs do not carry the file.
head_h=apps/maux/cli_help.h
if [ "$#" -eq 1 ] && git cat-file -e "$1:$head_h" 2>/dev/null; then
    files+=("$head_h")
elif [ "$#" -eq 0 ] && [ -f "$head_h" ]; then
    files+=("$head_h")
fi
if [ "$#" -eq 1 ]; then
    DEFS+=(-DDRAW_BENCH_ANY)
    git archive "$1" "${files[@]}" | tar -x -C "$W"
elif [ "$#" -eq 0 ]; then
    cp --parents "${files[@]}" "$W/"
else
    echo "usage: $0 [baseline-git-ref]" >&2
    exit 2
fi
ln -s "$PWD/sdk/maux/include" "$W/sdk/maux/include"
printf '#include <stdlib.h>\n' >"$W/time.h" # mos-sim declares its clock in stdlib.h
python3 - "$W/sdk/maux/common/net.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
source = p.read_text()
for old, new in [('acia[1]', 'bench_status()'), ('acia[0] = b;', 'bench_put(b);'),
                 ('read(rxfd, chunk, sizeof chunk)', 'bench_read(rxfd, chunk, sizeof chunk)')]:
    if old not in source:
        raise SystemExit(f'benchmark shim anchor missing: {old}')
    source = source.replace(old, new)
p.write_text('unsigned char bench_status(void);\nvoid bench_put(unsigned char);\n'
             'int bench_read(int, void *, unsigned);\n' + source)
PY
# A2-1256: -fno-jump-tables is a mos-sim workaround, not a code change.
# mos-sim applies the NMOS JMP (abs) page-wrap to JMP (abs,X) as well
# (the 65C02 reads the full pointer, and llvm-mos emits page-crossing
# jump tables for the real target).  When the LTO layout puts an SDK
# jump-table entry on a page boundary (the print() switch does now),
# mos-sim jumps to garbage and aborts.  Compare chains keep the bench
# off that path; the measured X11 bytes, counts and crc are unchanged
# (draw: WRITE=99/crc 29bb, exchange: READ=5 WRITE=5/crc 8552).
# A2-1495: -Oz is the shipped a2xterm build's level (Makefile).  At -Os
# A2-1488's larger xt_feed cannot allocate registers under mos-sim; the
# -Oz draw stream is layout-independent (identical at -Oz and -fno-inline).
"$L/mos-sim-clang" -mcpu=mos65c02 -Oz -fno-jump-tables "${DEFS[@]}" -I "$W" -I sdk/maux/include \
    -o "$W/draw" scripts/a2xterm-host/drawing-bench.c \
    "$W/os/maux/x11/x11_client.c" "$W/os/maux/x11/x11_proto.c" \
    $([ -f "$W/$asm" ] && printf %s "$W/$asm")
for mode in e d; do
    result=$(printf '%s' "$mode" | "$L/mos-sim" --cmos --cycles "$W/draw" 2>&1) || {
        printf '%s\n' "$result" >&2
        exit 1
    }
    printf '%s\n' "$result"
    if [ "$mode" = d ] && [ "$#" -eq 0 ] && [[ $result != *'WRITE=99 '* ]]; then
        echo 'expected one gateway WRITE per dirty span plus cursor overlays' >&2
        exit 1
    fi
done
