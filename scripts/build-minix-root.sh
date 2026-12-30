#!/usr/bin/env bash
# build-minix-root.sh -- deterministic, writable Minix v2 root image (A2-729).
#
#   scripts/build-minix-root.sh
#
# Builds build/disks/maux-root.minix: a 16 MiB Minix v2 filesystem (1 KiB
# zones, clean s_state=1, 50% inode slack) populated with the full 83-tool
# set in /bin (mode 0755, the P13 $0800 load convention), /etc/{passwd,
# group,rc.conf,motd}, and writable /var/run, /tmp, /usr/log (0755).
#
# Assembly: the tools are staged onto a fresh ProDOS volume with acx
# (BIN/HTTPGET etc., uppercase), every ProDOS directory-entry date is then
# patched to a fixed stamp, and `a2minix import-po --lowercase` folds the
# tree to Minix lowercase paths. Two fresh assemblies must produce a
# byte-identical image (verified in-script); every /bin/* and /etc/* file
# is byte-compared against its staging source. HOST-only: never runs MAME.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

: "${TMPDIR:=$ROOT/build/tmp}"; export TMPDIR; mkdir -p "$TMPDIR"
: "${GOCACHE:=$ROOT/build/tmp/gocache}"; export GOCACHE; mkdir -p "$GOCACHE"
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2MINIX="$ROOT/build/tools/a2minix"
OUT="$ROOT/build/disks/maux-root.minix"
STAGE="$ROOT/build/minix-root-stage"
LOG="$ROOT/build/reports/minix-root.log"
mkdir -p "$ROOT/build/disks" "$STAGE" "$ROOT/build/tools" "$ROOT/build/reports"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
die() { echo "build-minix-root: $*" | tee -a "$LOG" >&2; exit 1; }

# The tool set is single-sourced from the playground card script: the root
# image carries exactly the card's BIN/ set, no more, no fewer.
TOOLS=$(sed -n 's/^TOOLS="\(.*\)"$/\1/p' "$ROOT/scripts/build-playground-card.sh")
[ -n "$TOOLS" ] || die "could not extract TOOLS from scripts/build-playground-card.sh"
NTOOLS=$(echo $TOOLS | wc -w)
# A2-1637: the timezone tools (date, ls, tzset) joined the card set.
[ "$NTOOLS" -eq 86 ] || die "expected the 86-tool card set, extracted $NTOOLS tools"
say "== minix root: $NTOOLS tools (from build-playground-card.sh TOOLS) =="

# Fixed ProDOS stamp for every staging directory entry, so the Minix inode
# mtimes import-po derives from them are build-independent (acx stamps
# imports with the host date): 2026-01-01 00:00.
PO_DATE=$(( (2026-1900) << 9 | 1 << 5 | 1 ))
patch_po_dates() {
    python3 - "$1" "$PO_DATE" <<'PYEOF'
import struct, sys
path, date_word = sys.argv[1], int(sys.argv[2])
img = bytearray(open(path, "rb").read())
BLK = 512
def entry_dates(blk, off):
    # creation date/time @24/@26, modification date/time @33/@35
    struct.pack_into("<H", img, blk * BLK + off + 24, date_word)
    struct.pack_into("<H", img, blk * BLK + off + 26, 0)
    struct.pack_into("<H", img, blk * BLK + off + 33, date_word)
    struct.pack_into("<H", img, blk * BLK + off + 35, 0)
def walk(blk):
    # first entry of the volume dir (block 2) carries entry_len/epb at +31/+32
    hdr = 2 * BLK + 4
    entry_len, epb = img[hdr + 31], img[hdr + 32]
    while blk:
        nxt = struct.unpack_from("<H", img, blk * BLK + 2)[0]
        for i in range(epb):
            off = 4 + i * entry_len
            st = img[blk * BLK + off] >> 4
            if st == 0:
                continue
            entry_dates(blk, off)
            if st == 0xD:  # subdirectory: recurse into its key block chain
                walk(struct.unpack_from("<H", img, blk * BLK + off + 17)[0])
        blk = nxt
walk(2)
open(path, "wb").write(img)
PYEOF
}

# Deterministic /etc/motd bytes (no etc/motd ships in the tree yet).
printf 'Wozix Minix v2 root (A2-729): 83 tools in /bin.\nGateway route is the default (ENABLE_NETD=NO in /etc/rc.conf).\n' > "$STAGE/motd.txt"

say "== build a2minix + $NTOOLS tool bins =="
go build -o "$A2MINIX" ./cmd/a2minix >>"$LOG" 2>&1 || die "a2minix build failed (see $LOG)"
TOTAL=0
for t in $TOOLS; do
    [ -f "$ROOT/apps/maux/$t.c" ] || die "no source for tool $t"
done
stage_make_tools $TOOLS >>"$LOG" 2>&1 || die "tool build failed (see $LOG)"
for t in $TOOLS; do
    TOTAL=$((TOTAL + $(stat -c%s "$ROOT/build/bin/maux-llvm/$t.bin")))
done
say "  tools built: $TOTAL bytes total"

build_image() {
    local dest="$1" po="$STAGE/root.po" mb
    rm -rf "$STAGE/work"; mkdir -p "$STAGE/work"
    mb=$(( (TOTAL + 1048575) / 1048576 + 4 ))
    [ "$mb" -lt 8 ] && mb=8
    "$ACX" create -d="$po" -s="${mb}M" --prodos -n=MAUXROOT >>"$LOG" 2>&1 \
        || die "acx create failed"
    for d in BIN ETC VAR VAR/RUN TMP USR USR/LOG; do
        "$ACX" mkdir -d="$po" "$d" >>"$LOG" 2>&1 || die "acx mkdir $d failed"
    done
    for t in $TOOLS; do
        local up
        up=$(echo "$t" | tr a-z A-Z)
        "$ACX" import -f -d="$po" --raw -t BIN -a 0x0800 --dir=BIN -n "$up" \
            "$ROOT/build/bin/maux-llvm/$t.bin" >>"$LOG" 2>&1 \
            || die "acx import BIN/$up failed"
    done
    "$ACX" import -f -d="$po" --raw -t TXT --dir=ETC -n RC.CONF "$ROOT/etc/rc.conf" >>"$LOG" 2>&1 || die "acx import RC.CONF failed"
    "$ACX" import -f -d="$po" --raw -t TXT --dir=ETC -n PASSWD "$ROOT/etc/passwd" >>"$LOG" 2>&1 || die "acx import PASSWD failed"
    "$ACX" import -f -d="$po" --raw -t TXT --dir=ETC -n GROUP "$ROOT/etc/group" >>"$LOG" 2>&1 || die "acx import GROUP failed"
    "$ACX" import -f -d="$po" --raw -t TXT --dir=ETC -n MOTD "$STAGE/motd.txt" >>"$LOG" 2>&1 || die "acx import MOTD failed"
    patch_po_dates "$po"
    rm -f "$dest"
    "$A2MINIX" import-po --lowercase --free-pct 50 -z 16384 "$po" "$dest" >>"$LOG" 2>&1 \
        || die "import-po failed (see $LOG)"
}

say "== assemble maux-root.minix (twice, for the reproducibility proof) =="
build_image "$OUT"
build_image "$STAGE/repro.minix"
SHA1=$(sha256sum "$OUT" | cut -d' ' -f1)
SHA2=$(sha256sum "$STAGE/repro.minix" | cut -d' ' -f1)
rm -f "$STAGE/repro.minix"
[ "$SHA1" = "$SHA2" ] || die "reproducibility FAIL: $SHA1 != $SHA2"
say "  reproducible: sha256 $SHA1 (two fresh assemblies identical)"

say "== byte-exact parity vs staging sources =="
for t in $TOOLS; do
    "$A2MINIX" cat "$OUT" "/bin/$t" | cmp -s - "$ROOT/build/bin/maux-llvm/$t.bin" \
        || die "parity FAIL: /bin/$t differs from staged bin"
done
for f in rc.conf passwd group; do
    "$A2MINIX" cat "$OUT" "/etc/$f" | cmp -s - "$ROOT/etc/$f" \
        || die "parity FAIL: /etc/$f differs"
done
"$A2MINIX" cat "$OUT" /etc/motd | cmp -s - "$STAGE/motd.txt" || die "parity FAIL: /etc/motd differs"
say "  parity: $NTOOLS /bin/* + 4 /etc/* byte-exact"

say "== superblock: clean state + utilization =="
python3 - "$OUT" <<'PYEOF'
import struct, sys
img = open(sys.argv[1], "rb").read()
sb = struct.unpack_from("<HHHHHHIHHI", img, 1024)
ninodes, nzones16, imapb, zmapb, firstdata, logz, maxsize, magic, state, zones = sb
assert magic == 0x2478, f"bad magic {magic:#x}"
assert state == 1, f"s_state={state}, want clean (1)"
imap = img[2048:2048 + imapb * 1024]
zmap = img[2048 + imapb * 1024:2048 + (imapb + zmapb) * 1024]
def busy(bm, n):
    return sum(1 for i in range(n) if bm[i // 8] >> (i % 8) & 1)
ib, zb = busy(imap, ninodes), busy(zmap, zones)
print(f"  inodes: {ib} used / {ninodes} ({ib * 100 // max(ninodes,1)}%)")
print(f"  zones:  {zb} used / {zones} ({zb * 100 // max(zones,1)}%) firstdatazone={firstdata}")
print(f"  s_state=1 (clean), image {len(img)} bytes")
PYEOF

say "== fsck: a2minix (read-only, sha must not change) =="
"$A2MINIX" fsck "$OUT" >>"$LOG" 2>&1 || die "a2minix fsck failed (see $LOG)"
SHA3=$(sha256sum "$OUT" | cut -d' ' -f1)
[ "$SHA1" = "$SHA3" ] || die "a2minix fsck modified the image"
say "  a2minix fsck PASS, sha256 unchanged"

if command -v fsck.minix >/dev/null 2>&1; then
    say "== fsck: /sbin/fsck.minix -f (on a copy) =="
    cp "$OUT" "$STAGE/fsck-copy.minix"
    fsck.minix -f "$STAGE/fsck-copy.minix" >>"$LOG" 2>&1 \
        || die "fsck.minix -f failed (see $LOG)"
    rm -f "$STAGE/fsck-copy.minix"
    say "  fsck.minix -f PASS"
else
    say "  fsck.minix not present on host; skipped"
fi

say "build-minix-root: PASS $OUT sha256 $SHA1"
