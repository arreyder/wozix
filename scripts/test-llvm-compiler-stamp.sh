#!/bin/sh
# Regression test for the LLVM-MOS compiler stamp (A2-431, fixed by A2-435).
# Self-contained: all fixtures live under a mktemp scratch dir, nothing is
# written to the worktree, and the toolchain under test is fake (so this runs
# without the real llvm-mos-repaired toolchain or any build outputs).
#
# The fake bindir mirrors the real llvm-mos-repaired/bin layout: a real
# `clang`, `mos-common-clang -> clang`, a real `lld`, `ld.lld -> lld`, and
# NO `mos-clang` (A2-435 review catch).
#
# Proves, in order:
#   1. first run creates the stamp with the exact SHA-256(s);
#   2. rerun with an unchanged compiler is a strict no-op (same content,
#      same inode: the stamp file is NOT rewritten);
#   3. modifying a compiler binary (or swapping its symlink target) updates
#      the stamp, and a makefile wired like the real Makefile rebuilds the
#      dependent target (and only then);
#   4. a missing compiler binary fails closed with a clear non-zero error
#      and leaves no stamp behind.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
STAMP_SH=$HERE/llvm-compiler-stamp.sh
WORK=$(mktemp -d "${TMPDIR:-/tmp}/llvm-stamp-test.XXXXXX")
trap 'rm -rf "$WORK"' EXIT INT TERM
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "PASS: $1"; }
bad() { fail=$((fail + 1)); echo "FAIL: $1"; }
[ -x "$STAMP_SH" ] || { echo "stamp script not executable" >&2; exit 2; }

# Fake toolchain mirroring llvm-mos-repaired/bin (no mos-clang).
BIN=$WORK/fake-tc
mkdir -p "$BIN"
printf 'clang-driver-bytes-v1' >"$BIN/clang"
ln -s clang "$BIN/mos-common-clang"
printf 'linker-bytes-v1' >"$BIN/lld"
ln -s lld "$BIN/ld.lld"
STAMP=$WORK/stamp

D_DRIVER=$(sha256sum "$BIN/clang" | cut -d' ' -f1)
D_LD=$(sha256sum "$BIN/lld" | cut -d' ' -f1)

# --- 1. first run creates the stamp with exact digests ---------------------
if "$STAMP_SH" "$BIN" "$STAMP"; then
  want=$(printf '%s  mos-common-clang\n%s  ld.lld\n' "$D_DRIVER" "$D_LD")
  if [ "$(cat "$STAMP")" = "$want" ]; then ok "stamp created with exact SHA-256s"; else bad "stamp content wrong: $(cat "$STAMP")"; fi
else
  bad "stamp creation failed"
fi

# --- 2. rerun is a strict no-op (same inode => file not rewritten) ---------
INO_BEFORE=$(stat -c %i "$STAMP")
if "$STAMP_SH" "$BIN" "$STAMP"; then
  if [ "$(stat -c %i "$STAMP")" = "$INO_BEFORE" ] && [ "$(cat "$STAMP")" = "$want" ]; then
    ok "unchanged compiler: stamp untouched (same inode, same content)"
  else
    bad "unchanged compiler rewrote the stamp"
  fi
else
  bad "stamp rerun failed"
fi

# --- 3a. modifying a binary updates the stamp -----------------------------
printf 'clang-driver-bytes-v1-patched' >"$BIN/clang"
D_DRIVER2=$(sha256sum "$BIN/clang" | cut -d' ' -f1)
if "$STAMP_SH" "$BIN" "$STAMP"; then
  if grep -q "^$D_DRIVER2  mos-common-clang$" "$STAMP" && ! grep -q "^$D_DRIVER " "$STAMP"; then
    ok "modified binary updates the stamp digest"
  else
    bad "stamp digest did not follow the modified binary"
  fi
else
  bad "stamp update after modification failed"
fi

# --- 3b. swapping the symlink target updates the stamp ----------------------
printf 'clang-driver-bytes-v3' >"$BIN/clang.alt"
ln -sfn clang.alt "$BIN/mos-common-clang"
D_DRIVER3=$(sha256sum "$BIN/clang.alt" | cut -d' ' -f1)
if "$STAMP_SH" "$BIN" "$STAMP" && grep -q "^$D_DRIVER3  mos-common-clang$" "$STAMP"; then
  ok "symlink-target swap updates the stamp digest"
else
  bad "symlink-target swap missed by the stamp"
fi

# --- 3c. make rebuilds the dependent only when the stamp moves -------------
# Mirror of the Makefile block (same rule shape, parameterized): proves the
# no-op/rebuild make semantics that the real wiring relies on. The binary
# list matches LLVM_MOS_BINS in the Makefile (mos-common-clang, ld.lld).
cat >"$WORK/Minimake" <<'EOF'
STAMP_DEPS := $(wildcard $(BDIR)/mos-common-clang $(BDIR)/ld.lld $(BDIR))
$(STAMP): $(STAMP_DEPS)
	@$(STAMP_SH) $(BDIR) $(STAMP)
out.txt: $(STAMP)
	@printf built >$@
EOF
MFLAGS="--no-print-directory -f $WORK/Minimake BDIR=$BIN STAMP=$WORK/mini.stamp STAMP_SH=$STAMP_SH"
# shellcheck disable=SC2086
make $MFLAGS -C "$WORK" out.txt >/dev/null || { bad "mini make initial build failed"; }
# strict no-op: -q exits 0 and -n prints no recipes
# shellcheck disable=SC2086
if make $MFLAGS -C "$WORK" -q out.txt; then ok "no-op rerun: make -q reports up to date"; else bad "no-op rerun: make -q wants a rebuild"; fi
# shellcheck disable=SC2086
if make $MFLAGS -C "$WORK" -n out.txt 2>&1 | grep -q 'llvm-compiler-stamp\|printf built'; then
  bad "no-op rerun: make -n lists rebuild recipes"
else
  ok "no-op rerun: make -n lists no rebuild"
fi
printf 'clang-driver-bytes-v4' >"$BIN/clang.alt"
# shellcheck disable=SC2086
if make $MFLAGS -C "$WORK" -q out.txt; then bad "changed compiler: make -q still claims up to date"; else ok "changed compiler: make -q demands rebuild"; fi
# shellcheck disable=SC2086
make $MFLAGS -C "$WORK" out.txt >/dev/null || bad "rebuild after compiler change failed"
if [ "$(cat "$WORK/out.txt")" = "built" ]; then ok "dependent rebuilt after compiler change"; else bad "dependent not rebuilt"; fi
# shellcheck disable=SC2086
if make $MFLAGS -C "$WORK" -q out.txt; then ok "post-rebuild rerun is no-op again"; else bad "post-rebuild rerun still dirty"; fi

# --- 4. missing binary fails closed, no stamp left behind -------------------
rm -f "$BIN/ld.lld" "$WORK/neg.stamp"
if "$STAMP_SH" "$BIN" "$WORK/neg.stamp" 2>"$WORK/neg.err"; then
  bad "missing binary did not fail"
else
  if [ ! -e "$WORK/neg.stamp" ] && grep -q 'missing compiler binary' "$WORK/neg.err"; then
    ok "missing binary: clear error, no stamp written"
  else
    bad "missing binary: unclear error or stamp left behind"
  fi
fi

echo "llvm-stamp test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
