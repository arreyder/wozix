#!/usr/bin/env bash
# build-sp-card.sh [--softsp] [--boot] SLOT OUT -- A2-934: the test SmartPort card of
# os/maux/direct/test/sp.S for SLOT (1-7), the ROM image the CPU harness loads
# (sim.c --slot SLOT). --softsp gives it the A2Pico softSP's layout: entry $CnOA / $CnOD
# and "6ASoftSP" in the tail of the page. Slot 7 without --softsp is the card every
# earlier test used, byte for byte. --boot (A2-944) adds a boot ROM: entered at $Cn00 it reads
# block 0 of unit 1 to $0800 and enters it with X = slot * 16, as a card's firmware boots.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SOFT=
BOOT=
while [ "${1:-}" = --softsp ] || [ "${1:-}" = --boot ]; do
    if [ "$1" = --softsp ]; then SOFT=1; else BOOT=1; fi
    shift
done
SLOT=${1:?usage: build-sp-card.sh [--softsp] [--boot] SLOT OUT}
OUT=${2:?usage: build-sp-card.sh [--softsp] [--boot] SLOT OUT}
case "$SLOT" in [1-7]) ;; *) echo "build-sp-card: slot 1-7" >&2; exit 2 ;; esac
T=$(mktemp -d "${TMPDIR:-/tmp}/spcard.XXXXXX")
trap 'rm -rf "$T"' EXIT
base=$((0xC000 + SLOT * 256))
entry=$((base + (SOFT ? 0x0D : 0x23)))
cat >"$T/sp.ld" <<LD
/* A2-934: the test SmartPort card of sp.S in slot $SLOT. */
MEMORY { rom (rx) : ORIGIN = $(printf '0x%X' "$base"), LENGTH = $(printf '0x%X' $((0xC900 - base))) }
ENTRY(smartport)
SECTIONS {
    .rom : { KEEP(*(.rom)) } >rom
    .exp 0xC800 : { KEEP(*(.exp)) } >rom
}
ASSERT(smartport == $(printf '0x%X' "$entry"), "SmartPort dispatch must be at \$Cn$([ -n "$SOFT" ] && echo 0D || echo 23)")
OUTPUT_FORMAT { TRIM(rom) }
LD
"$ROOT/toolchains/.install/llvm-mos-repaired/bin/mos-common-clang" -mcpu=mos65c02 -nostdlib \
    -DSLOT="$SLOT" ${SOFT:+-DSOFTSP=1} ${BOOT:+-DBOOT=1} -T "$T/sp.ld" -o "$OUT" "$ROOT/os/maux/direct/test/sp.S"
