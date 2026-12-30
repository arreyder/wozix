#!/bin/sh
# A2-1946 (F6): deterministic host regression for find's ABSROOT
# relative-start absolutization (patch 0036 in third_party/patches/maux).
#
# Extracts the shipped ABSROOT routine VERBATIM from
# third_party/src/maux-patched/src/bin/findtop.s, wraps it in a
# minimal harness (stubbed SC_GETPFX answering the dogfood prefix
# "/root/os-dogfood/"), assembles with merlin32, and runs it under
# a2emu65. Cases:
#   1. "tarin"            -> "/root/os-dogfood/tarin"   (F6 shape)
#   2. "/abs/path"        -> unchanged
#   3. "./x"              -> unchanged (MKP_DOT owns dot idioms)
#   4. 60-char name       -> unchanged (would overflow PATHBUF)
# Red first: on a tree without ABSROOT the extraction fails.
#
# Requires: third_party/src/maux-patched seeded (stage-preflight
# seed or a sibling worktree copy), merlin32, a2emu65. HOST only.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PATCHED="${MAUX_PATCHED:-$ROOT/third_party/src/maux-patched}"
TOP="$PATCHED/src/bin/findtop.s"
[ -f "$TOP" ] || { echo "FAIL: $TOP missing (seed maux-patched first)"; exit 1; }
MERLIN=$(command -v merlin32 || true)
[ -n "$MERLIN" ] || MERLIN="$ROOT/toolchains/.install/maux-tools/bin/merlin32"
[ -x "$MERLIN" ] || { echo "FAIL: merlin32 not found"; exit 1; }
EMU=$(command -v a2emu65 || true)
[ -n "$EMU" ] || EMU="$HOME/.local/bin/a2emu65"
[ -x "$EMU" ] || { echo "FAIL: a2emu65 not found"; exit 1; }
TMP=$(mktemp -d "${TMPDIR:-/tmp}/a2-1946-absrot.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
python3 - "$TOP" "$TMP/absroot.s" <<'PYEOF'
import sys
lines = open(sys.argv[1]).read().splitlines()
start = None
for i, l in enumerate(lines):
    if l.startswith("ABSROOT"):
        start = i
        break
if start is None:
    sys.exit("ABSROOT not found in findtop.s (pre-patch tree)")
end = start + 1
while end < len(lines) and not lines[end].startswith("* WALK") and not lines[end].startswith("*---"):
    end += 1
# back up to the dashed separator line before WALK comment block
body = lines[start:end]
while body and (body[-1].startswith("*---") or body[-1].strip() == ""):
    body.pop()
open(sys.argv[2], "w").write("\n".join(body) + "\n")
print(f"extracted ABSROOT: {len(body)} lines")
PYEOF
cat > "$TMP/harness.s" <<'EOF'
* -- A2-1946 harness: runs the extracted ABSROOT verbatim.
            org   $0800
PTR0        equ   $F0
PTR1        equ   $F2
PTR2        equ   $F4
MLI_PTH_MAXLN equ 64
START       lda   #<SRC1
            ldx   #>SRC1
            jsr   FILLCASE
            jsr   ABSROOT
            lda   #<RES1
            ldx   #>RES1
            jsr   OUTCASE
            lda   #<SRC2
            ldx   #>SRC2
            jsr   FILLCASE
            jsr   ABSROOT
            lda   #<RES2
            ldx   #>RES2
            jsr   OUTCASE
            lda   #<SRC3
            ldx   #>SRC3
            jsr   FILLCASE
            jsr   ABSROOT
            lda   #<RES3
            ldx   #>RES3
            jsr   OUTCASE
            lda   #<SRC4
            ldx   #>SRC4
            jsr   FILLCASE
            jsr   ABSROOT
            lda   #<RES4
            ldx   #>RES4
            jsr   OUTCASE
:HALT       jmp   :HALT
* FILLCASE: A/X -> asc string (NUL term). Copy to PATHBUF, set PATHLEN.
FILLCASE    sta   PTR2
            stx   PTR2+1
            ldy   #0
:lp         lda   (PTR2),y
            sta   PATHBUF,y
            beq   :done
            iny
            bne   :lp
:done       sty   PATHLEN
            rts
* OUTCASE: A/X -> dest. Copy PATHLEN bytes + NUL, PATHLEN at +79.
OUTCASE     sta   PTR2
            stx   PTR2+1
            ldy   #0
:lp         lda   PATHBUF,y
            sta   (PTR2),y
            beq   :done
            iny
            bne   :lp
:done       lda   PATHLEN
            ldy   #79
            sta   (PTR2),y
            rts
* SC_GETPFX stub: A/X -> ABSPARM. Fill buffer with count-prefixed
* 7-bit "/root/os-dogfood/" (the kernel's GET_PREFIX shape).
SC_GETPFX   lda   ABSPARM+1
            sta   PTR2
            lda   ABSPARM+2
            sta   PTR2+1
            ldy   #0
:cp         lda   PFXTAB,y
            sta   (PTR2),y
            iny
            cpy   #18
            bcc   :cp
            ldy   #1
:strip      lda   (PTR2),y
            and   #$7F
            sta   (PTR2),y
            iny
            cpy   #18
            bcc   :strip
            clc
            rts
PFXTAB      dfb   17
            asc   "/root/os-dogfood/"
SRC1        asc   "tarin"
            dfb   0
SRC2        asc   "/abs/path"
            dfb   0
SRC3        asc   "./x"
            dfb   0
SRC4        asc   "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
            dfb   0
* ---- extracted ABSROOT lands here (verbatim) ----
EOF
cat "$TMP/absroot.s" >> "$TMP/harness.s"
cat >> "$TMP/harness.s" <<'EOF'
* ---- buffers ----
PATHLEN     ds    1
PATHBUF     ds    65
PFXBUF      ds    65
ABSPARM     ds    3
ABSN        ds    1
RES1        ds    80
RES2        ds    80
RES3        ds    80
RES4        ds    80
            end   START
EOF
# Merlin32: assemble. Output binary is harness.bin next to source.
(cd "$TMP" && "$MERLIN" harness.s >/dev/null 2>&1) || {
    echo "FAIL: merlin32 assembly failed"; (cd "$TMP" && "$MERLIN" harness.s 2>&1 | tail -n 20); exit 1; }
BIN="$TMP/harness"
[ -f "$BIN" ] || { echo "FAIL: harness binary not produced"; exit 1; }
"$EMU" --load main:0x0800:"$BIN" --pc 0x0800 --max-cycles 200000 \
    --dump main:0x0800:2000 > "$TMP/dump.txt" 2>&1 || true
python3 - "$TMP/dump.txt" <<'PYEOF'
import re, sys
text = open(sys.argv[1]).read()
m = re.search(r"main:\$0800: (.*)", text)
if not m:
    print(text[:2000]); sys.exit("FAIL: no dump line from a2emu65")
data = bytes(int(h, 16) for h in m.group(1).split())
masked = bytes(b & 0x7F for b in data)
fails = []
def chk(name, cond):
    print(("ok: " if cond else "FAIL: ") + name)
    if not cond: fails.append(name)
chk("case1 tarin absolutized", b"/root/os-dogfood/tarin\x00" in masked)
chk("case2 absolute unchanged (not double-prefixed)",
    b"/abs/path\x00" in masked and b"os-dogfood//abs/path" not in masked)
chk("case3 dot idiom unchanged (not prefixed)",
    b"./x\x00" in masked and b"os-dogfood/./x" not in masked)
chk("case4 overflow unchanged (not prefixed)",
    b"a" * 60 in masked and b"os-dogfood/" + b"a" * 10 not in masked)
if fails:
    print("test-a21946-find-absroot: FAIL"); sys.exit(1)
print("test-a21946-find-absroot: PASS")
PYEOF
