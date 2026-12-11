#!/usr/bin/env bash
# A2-743: headless MAME qualification harness for M7 Phase 5 ProDOS
# eviction + Minix root (lab 0023+0024+0025, A2-741 kernel + A2-738
# maux-root.minix). A2-795: pre-cutover checks run from BIN/P5SMOKE
# (P markers), the pre script's last block performs the cutover itself,
# prints its result with builtins only (`export`), and then spawns the
# post-cutover half in-process as `msh /mnt/MINIX/bin/P5POST` -- the
# mount path form is the one whose open still resolves after ProDOS
# retires (a `/bin/...` open boot-prefixes to the dead ProDOS volume
# through VR_XLATE_P).
#
#   scripts/test-m7-phase5-mame.sh --stage-only
#       HOST-only preflight (0 MAME/Docker runs): build a2minix +
#       a2screen + maux-root.minix, assemble the self-contained 2-unit
#       SmartPort scratch card build/m7-phase5/card.hdv (unit 1 ProDOS
#       boot volume, unit 2 RW copy of maux-root.minix at card block
#       65536), verify unit 1 via acx + extracted unit 2 via dual fsck,
#       validate the staged guest smoke script, and print the exact
#       headless MAME command for Flash.
#
#   scripts/test-m7-phase5-mame.sh
#       The real 1-boot run (<= 2 MAME runs): boots the staged card with
#       the target profile (no serial peer needed), captures the 80-col
#       screen continuously, and leaves RUN_DIR/{transcript.txt,disk.hdv}
#       for scripts/check-m7-phase5-run.py.
#
# Env inputs (all overridable; zero hardcoded sibling-worktree defaults):
#   BASE_PO            bootable ProDOS unit-1 base (default: synthesize
#                      from the pinned ProDOS_2_4_3.po cache seed)
#   MAUX_KERNEL_SYS    ProDOS SYSTEM kernel file (default: keep the
#                      base's copy, or omit on a synthesized card)
#   MAUX_KERNEL_NAME   ProDOS name for the kernel (default MAUX.SYSTEM)
#   B59_BIN            Bank-59 VFS image (default: keep base's B59VFS)
#   VBOOT_BIN          VFS boot glue (512 B, Main $0800) built against
#                      the kernel's symbol listing; without it VFS_BOOT
#                      never stages the MOUNT (A2-746)
#   VRES_BIN           VFS resident glue (768 B, Main $1000), same build
#   MSH_BIN            lab msh to stage as BIN/MSH (A2-746: the maux
#                      play volume carries only the maux `sh`, which
#                      has no functions or arithmetic; the P5SMOKE
#                      script needs the lab msh). Required to boot.
#   MINIX_ROOT_IMG     Minix root image (default: this tree's
#                      build/disks/maux-root.minix, built on demand)
#   MINIX_EXTRA_TOOLS  post-cutover tools the smoke runs that the
#                      A2-729 root image does not carry; extracted
#                      from MINIX_TOOL_PO's BIN/ and put in /bin
#                      (default: cat mv rm make sh echo df ln chmod;
#                      set empty to skip). df/ln/chmod matter: the
#                      P5POST checks exercise the maux tools' formats
#                      and rc semantics (A2-841: the Minix root's own
#                      df prints 1K-blocks/Use% and its chmod/mv
#                      return different errnos, failing the checks).
#                      echo matters: `run cutover` prints
#                      the captured cutover text through it
#                      post-switch (A2-795); sh matters: the smoke's
#                      DF_MINIX_ROW check statfs's /mnt/MINIX/bin/sh.
#   MINIX_TOOL_PO      volume the extra tools come from (default:
#                      BASE_PO -- the maux play volume's own tools)
#   M7_PHASE5_SELFMAKE=1  include the guest selfmake step (slower boot)
#   SELFMAKE_DIR       guest dir the selfmake runs in (/mnt/MINIX)
# Evidence: $OUT/{card.hdv,manifest.txt} and live $WORK/run1/.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
ACX="$ROOT/toolchains/.install/bin/acx"
A2SCREEN="$ROOT/build/tools/a2screen"
A2MINIX="$ROOT/build/tools/a2minix"
OUT="$ROOT/build/m7-phase5"
CARD="$OUT/card.hdv"
UNIT1="$OUT/unit1.po"
UNIT2="$OUT/unit2.img"
LOG="$ROOT/build/reports/m7-phase5-mame.log"

BASE_PO="${BASE_PO:-}"
MAUX_KERNEL_SYS="${MAUX_KERNEL_SYS:-}"
MAUX_KERNEL_NAME="${MAUX_KERNEL_NAME:-MAUX.SYSTEM}"
B59_BIN="${B59_BIN:-}"
VBOOT_BIN="${VBOOT_BIN:-}"
VRES_BIN="${VRES_BIN:-}"
MSH_BIN="${MSH_BIN:-}"
# A2-760 DIAGNOSTIC ONLY: the cutover segment pair rides with the kernel
# (the BASE_PO carries the pristine copies; the instrumented kernel needs
# its own, and nothing else stages them). Empty default = pristine path.
CSEG_BIN="${CSEG_BIN:-}"
KSEG_BIN="${KSEG_BIN:-}"
MINIX_ROOT_IMG="${MINIX_ROOT_IMG:-$ROOT/build/disks/maux-root.minix}"
MINIX_EXTRA_TOOLS="${MINIX_EXTRA_TOOLS-cat mv rm make sh echo df ln chmod}"
MINIX_TOOL_PO="${MINIX_TOOL_PO:-$BASE_PO}"
M7_PHASE5_SELFMAKE="${M7_PHASE5_SELFMAKE:-0}"
SELFMAKE_DIR="${SELFMAKE_DIR:-/mnt/MINIX}"

STAGE=0
for a in "$@"; do
    case "$a" in
        --stage-only) STAGE=1 ;;
        -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
        *) echo "test-m7-phase5-mame: unknown argument '$a'" >&2; exit 2 ;;
    esac
done
case "$M7_PHASE5_SELFMAKE" in 0|1) ;; *) echo "test-m7-phase5-mame: M7_PHASE5_SELFMAKE must be 0 or 1" >&2; exit 2 ;; esac

MAME_RUNS=0
EMU_PID=""
WORK=""
cleanup() {
    [[ -n $EMU_PID ]] && kill "$EMU_PID" 2>/dev/null || true
    emu_container_cleanup   # the MAME container this run named
}
trap cleanup EXIT INT TERM

mkdir -p "$OUT" "$ROOT/build/reports"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

# Every P5_ marker the staged guest scripts must be able to emit.
# A2-795 split: the pre script (BIN/P5SMOKE) emits the P markers and the
# cutover; the post script (/bin/P5POST on the Minix root) emits the C
# markers, the C_SELFMAKE* alternate (per M7_PHASE5_SELFMAKE) and P5-DONE.
PRE_REQUIRED="DF_MINIX_ROW DF_MINIX_K DF_PRODOS DF_NOPE DF_OVERLONG LN_LINK
LN_CAT LN_USAGE LN_PRODOS MV_ORDER DF_CONSOLE DF_MNT C_CUTOVER"
POST_REQUIRED="C_DF_ROOT C_DF_MNT C_DF_TTY C_MV_HL C_CHMOD_HL
C_MV_HL_CAT C_LINK C_LINK_CAT C_MV C_RM
C_CHMOD C_OVERLONG C_LINK2 C_LINK2_CAT C_REPEAT C_MV2 C_RM2"

# A2-845: the VFS glue is bound to one kernel's addresses.
if [[ -n $VRES_BIN && -n $MAUX_KERNEL_SYS ]]; then
    python3 -I -B "$ROOT/scripts/check-glue-binding.py" \
        "$(dirname "$VRES_BIN")/kbind.inc" "${MAUX_KERNEL_SYS}_Output.txt" 2>&1 | tee -a "$LOG"
    [[ ${PIPESTATUS[0]} == 0 ]] || exit 1
fi

say "== 1. host tools (a2minix, a2screen) =="
go build -o "$A2MINIX" ./cmd/a2minix >>"$LOG" 2>&1
go build -o "$A2SCREEN" ./cmd/a2screen >>"$LOG" 2>&1
say "  a2minix + a2screen built"

say "== 2. ROMs (staged for the live MAME command) =="
ROMSRC=""
for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [[ -d $c/apple2ee ]] && { ROMSRC=$c; break; }
done
[[ -n $ROMSRC ]] || { say "  FAIL: no MAME ROMs (roms/mame/apple2ee)"; exit 1; }
rm -rf "$ROOT/build/roms"
mkdir -p "$ROOT/build/roms"
cp -a "$ROMSRC" "$ROOT/build/roms/mame"
A2SCREEN_FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
[[ -f $A2SCREEN_FONT ]] || { say "  FAIL: no video ROM at $A2SCREEN_FONT"; exit 1; }
mkdir -p "$ROOT/build/sliproms/a2ssc"
python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
export MAME_ROMPATH="build/roms/mame;build/sliproms"
say "  roms: $ROMSRC -> build/roms/mame"

say "== 3. unit 2: RW copy of the Minix root image =="
if [[ ! -f $MINIX_ROOT_IMG ]]; then
    if [[ $MINIX_ROOT_IMG == "$ROOT/build/disks/maux-root.minix" ]]; then
        say "  building the default root image (build-minix-root.sh) ..."
        bash scripts/build-minix-root.sh >>"$LOG" 2>&1 ||
            { say "  FAIL: build-minix-root.sh (see $LOG)"; exit 1; }
    else
        say "  FAIL: MINIX_ROOT_IMG=$MINIX_ROOT_IMG not found"
        exit 1
    fi
fi
cp -f "$MINIX_ROOT_IMG" "$UNIT2"
chmod u+w "$UNIT2"
say "  unit 2 base: $MINIX_ROOT_IMG sha256 $(sha256sum "$MINIX_ROOT_IMG" | cut -d' ' -f1)"
# A2-795: the post-cutover script runs under the lab msh on the Minix
# root; overwrite the A2-729 image's msh with this tree's pinned build
# so the split smoke's msh idiom (functions, $((...)), slurp) is the
# one that executes post-switch. A2-841: stage the msh FIRST -- the
# image is nearly full, and a2minix put's post-op fsck corrupts the
# image when a large file lands after the extra tools.
if [[ -n $MSH_BIN ]]; then
    [[ -f $MSH_BIN ]] || { say "  FAIL: MSH_BIN=$MSH_BIN not found"; exit 1; }
    "$A2MINIX" rm "$UNIT2" "/bin/msh" >>"$LOG" 2>&1 || true
    "$A2MINIX" put "$UNIT2" "$MSH_BIN" "/bin/msh" --mode 0755 >>"$LOG" 2>&1 ||
        { say "  FAIL: staging /bin/msh into unit 2"; exit 1; }
    say "  unit 2 /bin/msh <- MSH_BIN ($(stat -c %s "$MSH_BIN") B sha256 $(sha256sum "$MSH_BIN" | cut -c1-16))"
fi
# A2-746/A2-795: the A2-729 root image carries the 83-tool card set
# only, and the post-cutover steps run cat/mv/rm/echo (and make when
# SELFMAKE=1) -- none of which are in that set. Stage them from the
# maux play volume's BIN/ (same kernel ABI, same $0800 convention)
# so the cutover's `/`-rooted fallback finds them at /bin/<tool>.
# echo is required: msh's echo is external and `run cutover` prints the
# captured cutover text through it after the switch.
if [[ -n $MINIX_EXTRA_TOOLS ]]; then
    [[ -n $MINIX_TOOL_PO && -f $MINIX_TOOL_PO ]] ||
        { say "  FAIL: MINIX_EXTRA_TOOLS needs a readable MINIX_TOOL_PO (BASE_PO=$BASE_PO)"; exit 1; }
    for t in $MINIX_EXTRA_TOOLS; do
        TU=$(echo "$t" | tr a-z A-Z)
        "$ACX" export --raw -d "$MINIX_TOOL_PO" -o "$OUT/x-$t.bin" "BIN/$TU" >/dev/null 2>&1 ||
            { say "  FAIL: BIN/$TU not on $MINIX_TOOL_PO"; exit 1; }
        # A2-841: df/ln/chmod already exist in the A2-729 image (its
        # own tools); remove the target first so the maux build lands.
        "$A2MINIX" rm "$UNIT2" "/bin/$t" >>"$LOG" 2>&1 || true
        "$A2MINIX" put "$UNIT2" "$OUT/x-$t.bin" "/bin/$t" --mode 0755 >>"$LOG" 2>&1 ||
            { say "  FAIL: staging /bin/$t into unit 2"; exit 1; }
        say "  unit 2 extra tool: /bin/$t <- $MINIX_TOOL_PO BIN/$TU $(sha256sum "$OUT/x-$t.bin" | cut -c1-16)"
    done
fi
U2BYTES=$(stat -c %s "$UNIT2")
U2SHA=$(sha256sum "$UNIT2" | cut -d' ' -f1)
say "  unit 2: $UNIT2 $U2BYTES B sha256 $U2SHA"

say "== 4. unit 1: ProDOS boot volume =="
if [[ -n $BASE_PO ]]; then
    [[ -f $BASE_PO ]] || { say "  FAIL: BASE_PO=$BASE_PO not found"; exit 1; }
    cp -f "$BASE_PO" "$UNIT1"
    say "  unit 1 base: $BASE_PO"
    if [[ -n $MAUX_KERNEL_SYS ]]; then
        [[ -f $MAUX_KERNEL_SYS ]] || { say "  FAIL: MAUX_KERNEL_SYS not found"; exit 1; }
        "$ACX" delete -d "$UNIT1" -n "$MAUX_KERNEL_NAME" >/dev/null 2>&1 || true
        "$ACX" import -f -d "$UNIT1" --raw -t SYS -a 0x2000 -n "$MAUX_KERNEL_NAME" "$MAUX_KERNEL_SYS" >/dev/null
        if [[ -n $CSEG_BIN ]]; then
            [[ -f $CSEG_BIN ]] || { say "  FAIL: CSEG_BIN not found"; exit 1; }
            "$ACX" delete -d "$UNIT1" -n CSEG >/dev/null 2>&1 || true
            "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0xE000 -n CSEG "$CSEG_BIN" >/dev/null
            say "  CSEG staged (aux 0xE000, diagnostic)"
        fi
        if [[ -n $KSEG_BIN ]]; then
            [[ -f $KSEG_BIN ]] || { say "  FAIL: KSEG_BIN not found"; exit 1; }
            "$ACX" delete -d "$UNIT1" -n KSEG >/dev/null 2>&1 || true
            "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0xD400 -n KSEG "$KSEG_BIN" >/dev/null
            say "  KSEG staged (aux 0xD400, diagnostic)"
        fi
        say "  kernel refreshed from MAUX_KERNEL_SYS as $MAUX_KERNEL_NAME"
    fi
    if [[ -n $B59_BIN ]]; then
        [[ -f $B59_BIN ]] || { say "  FAIL: B59_BIN not found"; exit 1; }
        "$ACX" delete -d "$UNIT1" -n B59VFS >/dev/null 2>&1 || true
        "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0200 -n B59VFS "$B59_BIN" >/dev/null
        say "  B59VFS refreshed from B59_BIN"
    fi
    if [[ -n $VBOOT_BIN ]]; then
        [[ -f $VBOOT_BIN ]] || { say "  FAIL: VBOOT_BIN not found"; exit 1; }
        "$ACX" delete -d "$UNIT1" -n VBOOT >/dev/null 2>&1 || true
        "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0800 -n VBOOT "$VBOOT_BIN" >/dev/null
        say "  VBOOT refreshed from VBOOT_BIN"
    fi
    if [[ -n $VRES_BIN ]]; then
        [[ -f $VRES_BIN ]] || { say "  FAIL: VRES_BIN not found"; exit 1; }
        "$ACX" delete -d "$UNIT1" -n VRES >/dev/null 2>&1 || true
        "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x1000 -n VRES "$VRES_BIN" >/dev/null
        say "  VRES refreshed from VRES_BIN"
    fi
else
    say "  no BASE_PO: synthesizing unit 1 from the pinned ProDOS seed"
    stage_preflight_seed_cache "${THIRD_PARTY_SRC:-~/wozix/a2-438}" "$ROOT" ProDOS_2_4_3.po >>"$LOG" 2>&1 ||
        { say "  FAIL: cannot seed ProDOS_2_4_3.po (see $LOG)"; exit 1; }
    rm -f "$UNIT1"
    "$ACX" create -d "$UNIT1" \
        -f "$ROOT/third_party/cache/ProDOS_2_4_3.po" \
        --prodos -n P5STAGE -s 32M >/dev/null 2>&1 ||
        { say "  FAIL: acx create unit 1"; exit 1; }
    if [[ -n $MAUX_KERNEL_SYS ]]; then
        [[ -f $MAUX_KERNEL_SYS ]] || { say "  FAIL: MAUX_KERNEL_SYS not found"; exit 1; }
        "$ACX" import -f -d "$UNIT1" --raw -t SYS -a 0x2000 -n "$MAUX_KERNEL_NAME" "$MAUX_KERNEL_SYS" >/dev/null
        if [[ -n $CSEG_BIN ]]; then
            [[ -f $CSEG_BIN ]] || { say "  FAIL: CSEG_BIN not found"; exit 1; }
            "$ACX" delete -d "$UNIT1" -n CSEG >/dev/null 2>&1 || true
            "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0xE000 -n CSEG "$CSEG_BIN" >/dev/null
            say "  CSEG staged (aux 0xE000, diagnostic)"
        fi
        if [[ -n $KSEG_BIN ]]; then
            [[ -f $KSEG_BIN ]] || { say "  FAIL: KSEG_BIN not found"; exit 1; }
            "$ACX" delete -d "$UNIT1" -n KSEG >/dev/null 2>&1 || true
            "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0xD400 -n KSEG "$KSEG_BIN" >/dev/null
            say "  KSEG staged (aux 0xD400, diagnostic)"
        fi
        say "  kernel staged as $MAUX_KERNEL_NAME"
    else
        say "  (no MAUX_KERNEL_SYS: card carries no kernel -- Flash supplies it)"
    fi
    if [[ -n $B59_BIN ]]; then
        [[ -f $B59_BIN ]] || { say "  FAIL: B59_BIN not found"; exit 1; }
        "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0200 -n B59VFS "$B59_BIN" >/dev/null
        say "  B59VFS staged"
    else
        say "  (no B59_BIN: card carries no B59VFS -- Flash supplies it)"
    fi
fi

# A2-746/A2-795: the maux play volume's shell is the maux `sh` (no
# functions, no $((...)), no case in the smoke's idiom); P5SMOKE is
# written for the lab msh. Stage MSH_BIN as BIN/MSH so the boot line
# `msh /bin/P5SMOKE` resolves pre-cutover (virtual root maps
# /bin -> /MAUX/BIN, so the ProDOS name is MSH). Post-cutover the same
# `msh` name resolves through the VFS to the Minix root's /bin/msh,
# which the base image already carries -- that is what makes the typed
# line's second command `msh /bin/P5POST` work after the switch.
if [[ -n $MSH_BIN ]]; then
    [[ -f $MSH_BIN ]] || { say "  FAIL: MSH_BIN=$MSH_BIN not found"; exit 1; }
    "$ACX" mkdir -d "$UNIT1" BIN >/dev/null 2>&1 || true
    "$ACX" delete -d "$UNIT1" -n MSH >/dev/null 2>&1 || true
    "$ACX" import -f -d "$UNIT1" --raw -t BIN -a 0x0800 --dir=BIN -n MSH "$MSH_BIN" >/dev/null ||
        { say "  FAIL: MSH import"; exit 1; }
    say "  BIN/MSH staged from MSH_BIN ($(stat -c %s "$MSH_BIN") B sha256 $(sha256sum "$MSH_BIN" | cut -c1-16))"
else
    say "  (no MSH_BIN: BIN/MSH absent -- the P5SMOKE boot line needs it)"
fi

say "== 5. guest smoke scripts (pre -> BIN/P5SMOKE; post -> /bin/P5POST) =="
sed -e "s/@SELFMAKE@/$M7_PHASE5_SELFMAKE/g" -e "s|@SELFMAKE_DIR@|$SELFMAKE_DIR|g" \
    "$ROOT/scripts/m7-phase5-smoke.msh" > "$OUT/p5smoke.msh"
SMOKE="$OUT/p5smoke.msh"
sed -e "s/@SELFMAKE@/$M7_PHASE5_SELFMAKE/g" -e "s|@SELFMAKE_DIR@|$SELFMAKE_DIR|g" \
    "$ROOT/scripts/m7-phase5-post.msh" > "$OUT/p5post.msh"
SMOKE_POST="$OUT/p5post.msh"
# A BASE_PO copy already carries BIN/; a synthesized seed volume does
# not, and acx import --dir fails into a missing directory.
"$ACX" mkdir -d "$UNIT1" BIN >/dev/null 2>&1 || true
SSZ=$(stat -c %s "$SMOKE")
(( SSZ <= 2200 )) || { say "  FAIL: staged pre script is $SSZ B (msh buffer caps near 2.5 KiB, limit 2200)"; exit 1; }
"$ACX" import -f -d "$UNIT1" --raw -t TXT -a 0 --dir=BIN -n P5SMOKE "$SMOKE" >/dev/null
"$ACX" export --raw -d "$UNIT1" -o "$OUT/p5smoke.out" BIN/P5SMOKE >/dev/null
cmp -s "$OUT/p5smoke.out" "$SMOKE" || { say "  FAIL: P5SMOKE import/export mismatch"; exit 1; }
PSSZ=$(stat -c %s "$SMOKE_POST")
(( PSSZ <= 2200 )) || { say "  FAIL: staged post script is $PSSZ B (msh buffer caps near 2.5 KiB, limit 2200)"; exit 1; }
"$A2MINIX" put "$UNIT2" "$SMOKE_POST" "/bin/P5POST" --mode 0755 >>"$LOG" 2>&1 ||
    { say "  FAIL: staging /bin/P5POST into unit 2"; exit 1; }
say "  BIN/P5SMOKE staged and byte-verified ($SSZ B); /bin/P5POST on the Minix root ($PSSZ B)"

say "== 6. assemble the 2-unit card =="
# A2-855: acx stamps the wall clock into every entry it writes; fix the dates
# so the same inputs give the same card.
go build -o "$ROOT/build/tools/a2disk" ./cmd/a2disk >>"$LOG" 2>&1
"$ROOT/build/tools/a2disk" normalize "$UNIT1" >>"$LOG" 2>&1 ||
    { say "  FAIL: a2disk normalize unit 1"; exit 1; }
cp -f "$UNIT1" "$CARD"
truncate -s $((65536 * 512)) "$CARD"
dd if="$UNIT2" of="$CARD" bs=512 seek=65536 conv=notrunc status=none
U2BLOCKS=$(( (U2BYTES + 511) / 512 ))
truncate -s $(((65536 + U2BLOCKS) * 512)) "$CARD"
CARDSHA=$(sha256sum "$CARD" | cut -d' ' -f1)
say "  card: $CARD $(stat -c %s "$CARD") B sha256 $CARDSHA"

say "== 7. HOST verification =="
FAILED=0
"$ACX" ls -r -d "$CARD" > "$OUT/unit1-ls.txt" 2>&1
grep -q "P5SMOKE" "$OUT/unit1-ls.txt" || { say "  FAIL: P5SMOKE missing on unit 1"; FAILED=1; }
if [[ -n $MAUX_KERNEL_SYS ]]; then
    grep -q "$MAUX_KERNEL_NAME" "$OUT/unit1-ls.txt" || { say "  FAIL: $MAUX_KERNEL_NAME missing on unit 1"; FAILED=1; }
fi
if [[ -n $B59_BIN ]]; then
    grep -q "B59VFS" "$OUT/unit1-ls.txt" || { say "  FAIL: B59VFS missing on unit 1"; FAILED=1; }
fi
if [[ -n $MSH_BIN ]]; then
    grep -qw "MSH" "$OUT/unit1-ls.txt" || { say "  FAIL: MSH missing on unit 1"; FAILED=1; }
fi
if [[ -n $VBOOT_BIN ]]; then
    grep -qw "VBOOT" "$OUT/unit1-ls.txt" || { say "  FAIL: VBOOT missing on unit 1"; FAILED=1; }
fi
if [[ -n $VRES_BIN ]]; then
    grep -qw "VRES" "$OUT/unit1-ls.txt" || { say "  FAIL: VRES missing on unit 1"; FAILED=1; }
fi
say "  unit 1 acx listing verified"
U2X="$OUT/unit2-x.img"
dd if="$CARD" of="$U2X" bs=512 skip=65536 count="$U2BLOCKS" status=none
cmp -s "$U2X" "$UNIT2" || { say "  FAIL: extracted unit 2 differs from the staged copy"; FAILED=1; }
"$A2MINIX" fsck "$U2X" >>"$LOG" 2>&1 || { say "  FAIL: a2minix fsck on extracted unit 2"; FAILED=1; }
/sbin/fsck.minix -f "$U2X" >>"$LOG" 2>&1 || { say "  FAIL: fsck.minix -f on extracted unit 2"; FAILED=1; }
say "  unit 2 dual fsck clean"
if [[ -n $MINIX_EXTRA_TOOLS ]]; then
    "$A2MINIX" ls "$U2X" /bin > "$OUT/unit2-bin.txt" 2>&1
    for t in $MINIX_EXTRA_TOOLS; do
        grep -qx "$t" "$OUT/unit2-bin.txt" || { say "  FAIL: /bin/$t missing from staged unit 2"; FAILED=1; }
    done
    grep -qx "P5POST" "$OUT/unit2-bin.txt" || { say "  FAIL: /bin/P5POST missing from staged unit 2"; FAILED=1; }
    say "  unit 2 extra tools present: $MINIX_EXTRA_TOOLS + P5POST"
fi
"$A2MINIX" cat "$U2X" /bin/P5POST 2>/dev/null | cmp -s - "$SMOKE_POST" ||
    { say "  FAIL: /bin/P5POST on unit 2 differs from the staged post script"; FAILED=1; }
if [[ -n $MSH_BIN ]]; then
    "$A2MINIX" cat "$U2X" /bin/msh 2>/dev/null | cmp -s - "$MSH_BIN" ||
        { say "  FAIL: /bin/msh on unit 2 differs from MSH_BIN"; FAILED=1; }
fi
grep -q "@SELFMAKE@\|@SELFMAKE_DIR@" "$SMOKE" "$SMOKE_POST" && { say "  FAIL: unsubstituted token in staged smoke script"; FAILED=1; }
for tag in $PRE_REQUIRED; do
    grep -q "$tag" "$SMOKE" || { say "  FAIL: staged pre script cannot emit P5_$tag"; FAILED=1; }
done
for tag in $POST_REQUIRED; do
    grep -q "$tag" "$SMOKE_POST" || { say "  FAIL: staged post script cannot emit P5_$tag"; FAILED=1; }
done
if [[ $M7_PHASE5_SELFMAKE == 1 ]]; then
    grep -q "C_SELFMAKE" "$SMOKE_POST" || { say "  FAIL: SELFMAKE=1 but no C_SELFMAKE marker"; FAILED=1; }
else
    grep -q "C_SELFMAKE_SKIP" "$SMOKE_POST" || { say "  FAIL: no C_SELFMAKE_SKIP marker"; FAILED=1; }
fi
for f in "$SMOKE" "$SMOKE_POST"; do
    Q=$(tr -cd '"' < "$f" | wc -c)
    (( Q % 2 == 0 )) || { say "  FAIL: unbalanced double quotes in $f"; FAILED=1; }
    [[ -z $(tail -c 1 "$f") ]] || { say "  FAIL: $f lacks trailing newline"; FAILED=1; }
done
grep -q "P5-DONE" "$SMOKE_POST" || { say "  FAIL: no P5-DONE sentinel in the staged post script"; FAILED=1; }
say "  staged scripts validated (pre $SSZ B / post $PSSZ B, all markers, quotes/newline/sentinel)"
{
    echo "# m7-phase5 card -- built by scripts/test-m7-phase5-mame.sh"
    echo "# branch: $(git -C "$ROOT" rev-parse --abbrev-ref HEAD) @ $(git -C "$ROOT" rev-parse --short HEAD)"
    echo "# card:   $(stat -c %s "$CARD") B sha256 $CARDSHA"
    echo "# unit 1: ProDOS boot volume (card block 0; base: ${BASE_PO:-synthesized})"
    echo "# unit 2: Minix v2 RW copy at card block 65536 ($U2BYTES B sha256 $U2SHA)"
    # A2-875: every input, shell-quoted, so the card restages from this file
    echo "# restage: (set -a; eval \"\$(sed -n 's/^# env //p' MANIFEST)\"; scripts/test-m7-phase5-mame.sh --stage-only)"
    for v in BASE_PO MAUX_KERNEL_SYS MAUX_KERNEL_NAME CSEG_BIN KSEG_BIN B59_BIN \
             VBOOT_BIN VRES_BIN MSH_BIN MINIX_ROOT_IMG MINIX_EXTRA_TOOLS \
             MINIX_TOOL_PO M7_PHASE5_SELFMAKE SELFMAKE_DIR; do
        printf '# env %s=%q\n' "$v" "${!v}"
    done
    for v in BASE_PO MAUX_KERNEL_SYS CSEG_BIN KSEG_BIN B59_BIN VBOOT_BIN \
             VRES_BIN MSH_BIN MINIX_ROOT_IMG MINIX_TOOL_PO; do
        [[ -z ${!v} ]] || printf '# sha256 %s %s\n' "$v" "$(sha256sum "${!v}" | cut -d' ' -f1)"
    done
} > "$OUT/manifest.txt"
say "  manifest: $OUT/manifest.txt"
[ "$FAILED" = 0 ] || { say "test-m7-phase5-mame: HOST verification FAILED"; exit 1; }

# A2-855: emulated seconds. The post-cutover half runs many external commands
# through the Minix mount at 13-45 guest seconds each; A2-846..854 were cut
# off at 900 while still working, which looked like a hang.
SECS=1500
[[ $M7_PHASE5_SELFMAKE == 1 ]] && SECS=2400

if ((STAGE)); then
    say "== 8. MAME command (not run: --stage-only) =="
    say "  MAME_ROMPATH=$MAME_ROMPATH scripts/emu-run.sh -i $CARD -o \$WORK/run1 -p target -d apple2ee -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=2400 -e A2_LIVE=1 -e \$'A2_KEYS=msh /bin/P5SMOKE\\r'  (a real CR: a literal backslash-r types as text; the pre script runs the post half itself)"
    say "  then: python3 scripts/check-m7-phase5-run.py \$WORK/run1"
    say "test-m7-phase5-mame: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

say "== 8. live boot (1 MAME run) =="
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/m7-phase5.XXXXXX")
say "  scratch: $WORK"
cp "$CARD" "$WORK/card.hdv"
emu_container_new CNAME
scripts/emu-run.sh -n "$CNAME" -i "$WORK/card.hdv" -o "$WORK/run1" -p target -d apple2ee \
    -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=2400 -e A2_LIVE=1 \
    ${A2_BANKDUMPS:+-e "A2_BANKDUMPS=$A2_BANKDUMPS"} \
    ${A2_MEMDUMPS:+-m "$A2_MEMDUMPS"} \
    -e $'A2_KEYS=msh /bin/P5SMOKE\r' >"$WORK/emu.log" 2>&1 &
EMU_PID=$!
n=0
# A2-746: emu-run rm -rf's and recreates RUN_DIR at startup (line 66),
# so anything the harness writes into it before that wipe is lost --
# two live attempts died in this race. cfg/ is created before the
# container starts and only after the wipe, so wait for it first.
i=0
while [[ ! -d $WORK/run1/cfg ]] && kill -0 "$EMU_PID" 2>/dev/null; do
    sleep 0.1; i=$((i + 1)); (( i > 600 )) && break
done
mkdir -p "$WORK/run1/ctl" "$WORK/run1/snaps"
: > "$WORK/run1/transcript.txt"
start=$(date +%s)
while kill -0 "$EMU_PID" 2>/dev/null; do
    # host-seconds watchdog, for a MAME that stops advancing
    if (( $(date +%s) - start > SECS / 2 + 180 )); then break; fi
    mkdir -p "$WORK/run1/ctl" "$WORK/run1/snaps"
    touch "$WORK/run1/ctl/snap"
    i=0
    while [[ ! -f $WORK/run1/ctl/snap.done && $i -lt 200 ]]; do sleep 0.05; i=$((i + 1)); done
    if [[ -f $WORK/run1/ctl/snap.done ]]; then
        rm -f "$WORK/run1/ctl/snap.done"
        for png in $(ls -t "$WORK"/run1/*.png 2>/dev/null || true); do
            n=$((n + 1))
            mv "$png" "$WORK/run1/snaps/$(printf '%05d' "$n").png"
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$WORK/run1/snaps/$(printf '%05d' "$n").png" >>"$WORK/run1/transcript.txt" 2>/dev/null || true
        done
    fi
    if grep -q "P5-DONE" "$WORK/run1/transcript.txt" 2>/dev/null; then break; fi
done
touch "$WORK/run1/ctl/exit" 2>/dev/null || true
wait "$EMU_PID" 2>/dev/null || true
EMU_PID=""
MAME_RUNS=$((MAME_RUNS + 1))
shots=$(ls "$WORK/run1/snaps" 2>/dev/null | wc -l)
say "  $WORK/run1: $shots 80-col captures"
if [[ -f $WORK/run1/disk.hdv ]]; then
    dd if="$WORK/run1/disk.hdv" of="$WORK/run1/unit2.img" bs=512 skip=65536 count="$U2BLOCKS" status=none 2>/dev/null || true
    say "  post-run unit 2 extracted to $WORK/run1/unit2.img"
fi
say "== evidence: $WORK =="
say "== containers left from this run: $(emu_container_left) =="
say "== MAME runs: $MAME_RUNS of 2 =="
say "test-m7-phase5-mame: live boot done; verify with scripts/check-m7-phase5-run.py $WORK/run1"
