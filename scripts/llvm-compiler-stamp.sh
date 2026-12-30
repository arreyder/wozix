#!/bin/sh
# LLVM-MOS compiler stamp (A2-431): record the content digest of the active
# compiler binaries so Make can invalidate LLVM-MOS outputs when the
# toolchain changes (swapped, rebuilt, or patched in place).
#
# Usage: llvm-compiler-stamp.sh <llvm-bin-dir> <stamp-file>
#
# The stamp file gets one "<sha256>  <role>" line per binary below, in fixed
# order, following symlinks (readlink -f) so a symlink swap or target
# replacement changes the digest (same principle as the a2cc server-side
# binary key in A2-429). The stamp's mtime moves ONLY when its content
# changes (cmp -s + atomic mv), so dependent make targets stay no-op.
# A missing/unreadable binary fails closed: non-zero exit, no stamp written.
set -u
if [ $# -ne 2 ]; then
  echo "usage: $0 <llvm-bin-dir> <stamp-file>" >&2
  exit 2
fi
bindir=$1
stamp=$2
tmp=$stamp.tmp.$$
cleanup() { rm -f "$tmp"; }
trap cleanup EXIT INT TERM
# Fixed role order keeps the stamp deterministic. Roles mirror the real
# llvm-mos-repaired/bin layout: mos-common-clang -> clang, ld.lld -> lld
# (there is no mos-clang there). Both are resolved before hashing.
for role in mos-common-clang ld.lld; do
  src=$bindir/$role
  if [ ! -e "$src" ]; then
    echo "llvm-compiler-stamp: missing compiler binary: $src" >&2
    exit 1
  fi
  # Resolve through symlinks so target swaps are detected by content.
  real=$(readlink -f "$src") || { echo "llvm-compiler-stamp: cannot resolve: $src" >&2; exit 1; }
  if [ ! -f "$real" ] || [ ! -r "$real" ]; then
    echo "llvm-compiler-stamp: unreadable compiler binary: $src (-> $real)" >&2
    exit 1
  fi
  sum=$(sha256sum "$real") || exit 1
  # shellcheck disable=SC2086
  set -- $sum
  printf '%s  %s\n' "$1" "$role" >>"$tmp" || exit 1
done
if [ -f "$stamp" ] && cmp -s "$tmp" "$stamp"; then
  # Unchanged: keep the old mtime so dependents stay no-op.
  exit 0
fi
mv "$tmp" "$stamp" || exit 1
trap - EXIT INT TERM
