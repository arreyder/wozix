#!/usr/bin/env bash
# Successive builds of one native program for the delta-transfer study
# (docs/research/compression-6502.md): A2MON.SYSTEM at ten consecutive
# commits that changed it, plus four edit-compile micro-iterations of the
# current source (one string, one inserted instruction, one constant,
# all three). Outputs build/zbench/delta/NN-name.sys (ordered).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
CL65=${CL65:-$ROOT/toolchains/.install/cc65/bin/cl65}
out=build/zbench/delta
rm -rf "$out"
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
build() { # dir name
  (cd "$1" && "$CL65" -t none --cpu 65SC02 -C apps/common/sys.cfg -o "$ROOT/$out/$2.sys" firmware/a2mon/a2mon.s)
}
i=0
for c in 324f7cf d841b73 1dcea13 20715f2 cc73f8d 4083b34 8d1454d af0ee19 18d86c0 e6a0a4d; do
  rm -rf "$tmp/src" && mkdir -p "$tmp/src"
  git archive "$c" firmware/a2mon apps/common | tar -x -C "$tmp/src"
  build "$tmp/src" "$(printf 'h%02d-%s' $i $c)"
  i=$((i + 1))
done
# The 8 KB high-speed monitor image at each commit of this branch.
hsbuild() { # dir name
  (cd "$1" && "$CL65" -t none --cpu 6502 --asm-define DISKLESS --asm-define DASHBOARD --asm-define STREAMCRC \
    --asm-define BAUD_SWITCH --asm-define HIGHSPEED --asm-define SLOT=3 -C firmware/a2mon/diskless.cfg \
    -Wl -D,__MONBASE__=0x9000 -Wl -D,__MONSIZE__=0x2200 -o "$ROOT/$out/$2.bin" firmware/a2mon/a2mon.s)
}
i=0
for c in a04bfa6 5c4f817 93764d0 71e4e51; do
  rm -rf "$tmp/src" && mkdir -p "$tmp/src"
  git archive "$c" firmware | tar -x -C "$tmp/src"
  hsbuild "$tmp/src" "$(printf 's%02d-%s' $i $c)"
  i=$((i + 1))
done
rm -rf "$tmp/src" && mkdir -p "$tmp/src"
cp -r firmware "$tmp/src/"
hsbuild "$tmp/src" "$(printf 's%02d-worktree' $i)"
# Micro-iterations from the working tree.
rm -rf "$tmp/src" && mkdir -p "$tmp/src"
git archive HEAD firmware/a2mon apps/common | tar -x -C "$tmp/src"
build "$tmp/src" m00-base
s=$tmp/src/firmware/a2mon/a2mon.s
sed -i 's/"A2MON 1 READY (SSC SLOT "/"A2MON 2 READY (SSC SLOT "/' "$s"
build "$tmp/src" m01-string
sed -i '0,/^cmd_hello:/s//cmd_hello:\n        nop/' "$s"
build "$tmp/src" m02-insn
sed -i 's/^MAXLEN  = 250 /MAXLEN  = 249 /' "$s"
build "$tmp/src" m03-const
ls -l "$out"
