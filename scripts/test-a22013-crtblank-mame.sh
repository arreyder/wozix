#!/usr/bin/env bash
# A2-2013 bounded MAME qual of A2-2010 (crtblank Shift/Open/Closed-Apple wake).
#
# One -nothrottle headless boot (container a2-2013-qual, 0 leftovers).  The
# committed build/bin/maux-llvm/crtblank.bin is staged on a base
# direct-workstation card; keys are typed through the ioport fields
# (A2_KEY_MODE=fields) and lone modifiers are held with the harness's
# {h:MOD:N} token.  Every saver run is timed by /bin/time so a phase whose
# modifier failed to wake is caught by the 20 s Return fallback (real >= 25 s).
#
#   scripts/test-a22013-crtblank-mame.sh --card IMG [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG=""
OUT="$ROOT/build/a22013-qual"
CHECK_ONLY=""
A2M="${A2MINIX:-$ROOT/build/tools/a2minix}"
while [ $# -gt 0 ]; do
    case "$1" in
    --card) IMG=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --check-only) CHECK_ONLY=$2; shift 2 ;;
    *) echo "usage: $0 --card IMG [--out DIR] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
[ -x "$A2M" ] || { echo "no a2minix ($A2M)" >&2; exit 1; }
BIN=build/bin/maux-llvm/crtblank.bin
CONTAINER="a2-2013-qual"
if [ -n "$CHECK_ONLY" ]; then
    OUT=$CHECK_ONLY
else
    [ -f "$IMG" ] || { echo "no card $IMG" >&2; exit 1; }
    mkdir -p "$OUT"
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" rm "$CARD" /bin/crtblank >/dev/null 2>&1 || true
    "$A2M" put "$CARD" "$BIN" /bin/crtblank --mode 0755 --gid 2048 >/dev/null
    "$A2M" cat "$CARD" /bin/crtblank | cmp -s - "$BIN" || { echo "staged crtblank differs" >&2; exit 1; }
    echo "base card: $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "crtblank.bin: $(sha256sum "$BIN" | cut -d' ' -f1) $(stat -c %s "$BIN") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$(dirname "$(dirname "$ROOT")")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"; mkdir -p "$OUT/roms"; cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    # phase N: run the saver, act, then the witness types "echo late >/root/lN".
    # Awake saver -> lN = "late"; still asleep -> it swallows the "e" -> lN
    # empty/absent.  No guest clock is trusted (time drifts under load).
    ph() {  # $1 = n, $2 = crtblank args, $3 = actions
        printf 'time crtblank %s 2>/root/t%s;echo r=$? >/root/q%s\r%s{w:600}echo late >/root/l%s\r{w:200}' "$2" "$1" "$1" "$3" "$1"
    }
    KEYS=$'\r\r'"{w:200}"
    KEYS+=$(ph 0 -n '{w:300}')                                  # control: no input
    KEYS+=$(ph 1 -n '{w:300}{h:open:90}')                       # blank, Open-Apple
    KEYS+=$(ph 2 '-n -c' '{w:300}{h:closed:90}')                # clock, 1.5 s tap
    KEYS+=$(ph 3 '-n -c' '{w:300}{h:closed:180}')               # clock, 3 s hold
    KEYS+=$(ph 4 '-n -m' '{w:300}{h:open:180}')                 # mousetext, 3 s hold
    KEYS+=$(ph 5 '-t 10' '{w:60}{h:open:180}{w:1500}{h:closed:180}')       # pre-saver Open ignored
    KEYS+=$(ph 6 '-t 10 -c' '{w:60}{h:open:180}{w:1500}{h:closed:180}')
    KEYS+=$(ph 7 -n '{w:300}{h:shift:180}')                     # Shift (no PB2 mod in MAME)
    KEYS+=$'ls /bin >/root/q8;echo r=$? >>/root/q8;du -s /etc >/root/q9;echo r=$? >>/root/q9;echo DONE >/root/qdone\r'
    printf '%s' "$KEYS" >"$OUT/keys.txt"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f 40000 -t 900 ${A2013_EXTRA_E:-} -e A2_CAPS=off -e A2_KEY_MODE=fields -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=1500 -k "$KEYS" >"$OUT/emu.log" 2>&1
    echo "emu-run rc=$?"
fi
DISK="$OUT/run/disk.hdv"
[ -f "$DISK" ] || { echo "no run disk" >&2; exit 1; }
gt() { "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'; }
SC="$OUT/scorecard.txt"; : >"$SC"; FAILED=0
check() { if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2" >>"$SC"; FAILED=$((FAILED+1)); fi; }
real_of() { gt "/root/t$1" | grep -o "real *[0-9.]*" | grep -o "[0-9.]*$" | head -1; }
for n in; do echo "-- t$n: $(gt /root/t$n | tr '\n' ' ') | q$n: $(gt /root/q$n | tr '\n' ' ')" >>"$SC"; done
[ -f "$OUT/run/modlog.txt" ] && { echo "-- modlog:" >>"$SC"; sed 's/^/   /' "$OUT/run/modlog.txt" >>"$SC"; }
lt() { python3 -c "import sys;v=sys.argv[1];sys.exit(0 if v and $2 else 1)" "$1" 2>/dev/null; }
lv() { gt "/root/l$1" | tr -d '\n'; }
for n in 0 1 2 3 4 5 6 7; do echo "-- phase $n: q=$(gt /root/q$n | tr '\n' ' ') t=$(real_of $n) l='$(lv $n)'" >>"$SC"; done
[ "$(lv 0)" != late ]; check $? "control: no input -> saver still asleep at the witness"
[ "$(lv 1)" = late ] && [ "$(gt /root/q1)" = r=0 ]; check $? "blank -n: Open-Apple 1.5 s wakes, rc 0"
[ "$(lv 3)" = late ] && [ "$(gt /root/q3)" = r=0 ]; check $? "clock -n -c: Closed-Apple 3 s hold wakes, rc 0"
[ "$(lv 4)" = late ] && [ "$(gt /root/q4)" = r=0 ]; check $? "mousetext -n -m: Open-Apple 3 s hold wakes, rc 0"
r=$(real_of 5); [ "$(lv 5)" = late ] && lt "$r" "float(v)>=10"
check $? "-t 10 blank: pre-saver Open ignored (real>=10), post-timeout Closed wakes [real=$r]"
r=$(real_of 6); [ "$(lv 6)" = late ] && lt "$r" "float(v)>=10"
check $? "-t 10 -c: pre-saver Open ignored (real>=10), post-timeout Closed wakes [real=$r]"
echo "-- info: clock 1.5 s tap l2='$(lv 2)'; Shift (MAME PB2 unmodded) l7='$(lv 7)'" >>"$SC"
q6=$(gt /root/q8); q7=$(gt /root/q9)
echo "$q6" | grep -q '^r=0$' && echo "$q6" | grep -qx 'crtblank' && echo "$q6" | grep -qx 'msh'
check $? "ls /bin rc 0, lists crtblank and msh"
echo "$q7" | grep -q '^r=0$' && echo "$q7" | grep -q '/etc'
check $? "du -s /etc rc 0 [$(echo "$q7" | head -1)]"
[ "$(gt /root/qdone)" = "DONE" ]; check $? "shell reached DONE sentinel"
gt /var/log/dmesg | grep -q 'Starting /bin/msh'; check $? "clean boot (dmesg)"
[ -z "$CHECK_ONLY" ] && emu_container_cleanup
left=$(docker ps -a --filter name="$CONTAINER" --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover $CONTAINER containers (left=$left)"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
[ "$FAILED" = 0 ] && { echo "test-a22013-crtblank-mame: PASS"; exit 0; }
echo "test-a22013-crtblank-mame: FAIL ($FAILED)" >&2; exit 1
