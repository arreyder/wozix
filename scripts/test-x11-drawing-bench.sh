#!/usr/bin/env bash
# Compile the same benchmark with the current sources or a baseline Git ref.
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/lib/stage-preflight.sh
stage_preflight_env "$PWD"
L="$STAGE_TOOLCHAINS/llvm-mos-repaired/bin"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
files=(apps/maux/a2xterm.c apps/maux/a2xterm_core.h
       sdk/maux/common/net.c sdk/maux/common/internal.h sdk/maux/common/net_window.h
       os/maux/x11/x11_client.c os/maux/x11/x11_client.h
       os/maux/x11/x11_proto.c os/maux/x11/x11_proto.h)
DEFS=()
# crc16() is in assembly since A2-1030; an older baseline ref has no such file.
asm=sdk/maux/llvm-mos/crc16.s
if [ "$#" -eq 0 ] || { [ "$#" -eq 1 ] && git cat-file -e "$1:$asm" 2>/dev/null; }; then
    files+=("$asm")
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
"$L/mos-sim-clang" -mcpu=mos65c02 -Os "${DEFS[@]}" -I "$W" -I sdk/maux/include \
    -o "$W/draw" scripts/a2xterm-host/drawing-bench.c \
    "$W/os/maux/x11/x11_client.c" "$W/os/maux/x11/x11_proto.c" \
    $([ -f "$W/$asm" ] && printf %s "$W/$asm")
for mode in e d; do
    result=$(printf '%s' "$mode" | "$L/mos-sim" --cmos --cycles "$W/draw" 2>&1) || {
        printf '%s\n' "$result" >&2
        exit 1
    }
    printf '%s\n' "$result"
    if [ "$mode" = d ] && [ "$#" -eq 0 ] && [[ $result != *'WRITE=98 '* ]]; then
        echo 'expected one gateway WRITE per dirty span plus cursor overlays' >&2
        exit 1
    fi
done
