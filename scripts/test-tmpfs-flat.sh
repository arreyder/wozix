#!/usr/bin/env bash
# test-tmpfs-flat.sh -- A2-1251: HOST test + audit of the flat Bank-58 tmpfs
# that backs /tmp and /var/run.
#
# `mkdir /tmp/a2t` fails on real silicon ("mkdir: cannot create /tmp/a2t")
# while `mkdir /a2t_m` on the Minix volume succeeds.  Root cause: the tmpfs
# is a FLAT 32-entry name table with no subdirectories, and its $C0 CREATE
# handler refuses a directory create with ACCESS ($4E) -- a kernel (Bank 58)
# limitation, not a userland bug.  This gate:
#   1. runs the REAL tmpfs backend (os/maux/direct/tmpfs/dispatch.c) on the
#      host against a Main-RAM model and checks that contract;
#   2. audits the front-end chain: pdos.c routes /tmp and /var/run to Bank 58
#      and maps directory creates to mx_mkdir on Minix, and /bin/mkdir issues
#      FTYPE_DIR/STYP_DIR and prints "cannot create" for any CREATE error.
# HOST only: no MAME, no Docker, no hardware.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
W="$ROOT/build/tmpfs-flat"
mkdir -p "$W"
FAIL=0
PASS=0
ok()  { PASS=$((PASS + 1)); echo "ok $1"; }
bad() { FAIL=$((FAIL + 1)); echo "FAIL $1: $2"; }

echo "== tmpfs: the real backend on the host =="
SRC=os/maux/direct/tmpfs/dispatch.c
GEN="$W/dispatch.c"
# dispatch.c's only absolute access is the page-one copy-cell pointer at $F7;
# point it at the host Main model.  Anything else that differs is a drift bug.
sed 's/(volatile const uint8_t \*)0xf7/(volatile const uint8_t *)(host_main + 0xf7)/' \
    "$SRC" >"$GEN"
if [ "$(diff "$SRC" "$GEN" | grep -c '^<')" = 1 ] \
   && [ "$(diff "$SRC" "$GEN" | grep -c '^>')" = 1 ] \
   && diff "$SRC" "$GEN" | grep '^<' | grep -q '(volatile const uint8_t \*)0xf7' \
   && diff "$SRC" "$GEN" | grep '^>' | grep -q 'host_main + 0xf7'; then
    ok shim-is-one-line
else
    bad shim-is-one-line "the host copy differs from the source by more than the $F7 hook"
fi

printf 'extern unsigned char host_main[];\n' >"$W/host_shim.h"
if gcc -std=c99 -O1 -g -Wall -Wextra -Werror \
       -Wno-int-to-pointer-cast -Wno-sign-compare \
       -include "$W/host_shim.h" \
       -I os/maux/direct/tmpfs -I os/maux/direct/test \
       -o "$W/tmpfs_host_test" "$GEN" \
       os/maux/direct/tmpfs/tmpfs_host_test.c 2>"$W/build.log"; then
    ok host-build
else
    bad host-build "$(tail -3 "$W/build.log")"
fi

if [ -x "$W/tmpfs_host_test" ]; then
    if "$W/tmpfs_host_test" >"$W/run.log" 2>&1; then
        ok host-run
    else
        bad host-run "$(grep -E 'FAIL|checks' "$W/run.log" | head -3)"
    fi
    sed 's/^/  /' "$W/run.log"
fi

echo "== tmpfs: the front-end chain (audit) =="
python3 -I -B - <<'PY' || FAIL=$((FAIL + 1))
import re
import sys

fails = 0
checks = 0

def check(cond, what):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print("FAIL", what)

def read(p):
    return open(p, encoding="utf-8", errors="replace").read()

t = read("os/maux/direct/tmpfs/dispatch.c")

# the flat table: one name per entry, a mount tag, a page head; no
# directory/parent/child field anywhere.
m = re.search(r"static struct entry \{(.*?)\} files\[32\];", t, re.S)
check(bool(m), "the tmpfs table is files[32]")
if m:
    body = m.group(1)
    check("char name[31]" in body, "an entry is a flat name[31]")
    check(not re.search(r"\b(parent|child|dir_ino|subdir)\b", body),
          "no parent/child link in an entry")

# the $C0 CREATE handler refuses a directory create with ACCESS
check(re.search(r"args\[4\] == 0x0f \|\| args\[7\] == 0x0d", t) is not None,
      "CREATE rejects FTYPE_DIR/STYP_DIR")
check(re.search(r"if \(args\[4\] == 0x0f \|\| args\[7\] == 0x0d\)\s*\n\s*return ACCESS;", t)
      is not None, "the directory CREATE returns ACCESS ($4E)")
check("mkdir" not in t and "MKDIR" not in t,
      "the backend has no mkdir opcode at all")

# only /tmp and /var/run are this backend's mounts
check('strncmp(p, "/tmp", 4)' in t and 'strncmp(p, "/var/run", 8)' in t,
      "mount_name owns /tmp and /var/run")
check('if (!root)\n        return ROOT_FS;' in t,
      "a path outside the mounts returns ROOT_FS (E_CALL, $01)")

p = read("os/maux/direct/pdos.c")
# the Minix volume maps the same type bytes to mx_mkdir ...
check(re.search(r"arg\[7\] == 0x0D \|\| arg\[4\] == 0x0F", p) is not None,
      "Minix do_create maps the dir bytes")
check("mx_mkdir(&pd.fs, path1" in p, "Minix do_create calls mx_mkdir")
# ... but every named op is offered to Bank 58 first
check("tmpfs_execute(cmd)" in p and "TMPFS_BANK != TMPFS_NONE" in p,
      "pdos.c routes named ops to Bank 58 when the tmpfs is present")
check("#define E_CALL      0x01" in p and "#define TMPFS_NONE 0xFF" in p,
      "E_CALL ($01) is the fall-through code")

import os
mk = "third_party/src/maux-patched/src/bin/mkdir.s"
if os.path.exists(mk):
    s = read(mk)
    check("CRPARM_FTYP dfb   FTYPE_DIR" in s and "CRPARM_STYP dfb   STYP_DIR" in s,
          "mkdir issues FTYPE_DIR/STYP_DIR")
    check('"mkdir: cannot create "' in s, "mkdir prints cannot create on any error")
    check("SC_CREAT" in s, "mkdir uses MLI CREATE")
else:
    print("note: %s absent (third_party symlink); mkdir.s checks skipped" % mk)

print("tmpfs-flat-audit: %d checks, %d failed" % (checks, fails))
sys.exit(1 if fails else 0)
PY

echo "test-tmpfs-flat: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
