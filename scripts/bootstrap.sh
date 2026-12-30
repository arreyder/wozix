#!/usr/bin/env bash
# Install pinned toolchains into toolchains/.install (repo-local, no sudo).
# Idempotent: each component is skipped if its stamp file matches the pin.
# Usage: scripts/bootstrap.sh [cc65|llvm-mos|acx|tnfsd|iipix|all]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck disable=SC1091
source "$ROOT/toolchains/versions.lock"
PREFIX="$ROOT/toolchains/.install"
CACHE="$ROOT/toolchains/.cache"
SRC="$ROOT/toolchains/.src"
mkdir -p "$PREFIX/bin" "$CACHE" "$SRC"
JOBS="$(nproc 2>/dev/null || echo 4)"

log() { printf '[bootstrap] %s\n' "$*" >&2; }
stamp_ok() { [[ -f "$PREFIX/.stamp-$1" && "$(cat "$PREFIX/.stamp-$1")" == "$2" ]]; }
stamp_set() { echo "$2" >"$PREFIX/.stamp-$1"; }

fetch() { # url dest sha256
  local url=$1 dest=$2 sum=$3
  if [[ ! -f "$dest" ]] || ! echo "$sum  $dest" | sha256sum -c --status; then
    log "download $url"
    curl -fL --retry 3 -o "$dest.part" "$url"
    mv "$dest.part" "$dest"
  fi
  echo "$sum  $dest" | sha256sum -c --status || { log "SHA256 MISMATCH for $dest"; exit 1; }
}

git_at() { # repo commit dir
  local repo=$1 commit=$2 dir=$3
  if [[ ! -d "$dir/.git" ]]; then git init -q "$dir"; git -C "$dir" remote add origin "$repo"; fi
  if [[ "$(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null)" != "$commit" ]]; then
    git -C "$dir" fetch -q --depth 1 origin "$commit"
    git -C "$dir" checkout -q --detach FETCH_HEAD
  fi
  [[ "$(git -C "$dir" rev-parse HEAD)" == "$commit" ]] || { log "commit mismatch in $dir"; exit 1; }
}

do_cc65() {
  stamp_ok cc65 "$CC65_COMMIT" && { log "cc65 up to date"; return; }
  git_at "$CC65_REPO" "$CC65_COMMIT" "$SRC/cc65"
  log "building cc65 @ ${CC65_COMMIT:0:10}"
  make -C "$SRC/cc65" clean >/dev/null 2>&1 || true
  make -C "$SRC/cc65" -j"$JOBS" PREFIX="$PREFIX/cc65" >"$CACHE/cc65-build.log" 2>&1 || { tail -30 "$CACHE/cc65-build.log"; exit 1; }
  rm -rf "$PREFIX/cc65"
  make -C "$SRC/cc65" install PREFIX="$PREFIX/cc65" >>"$CACHE/cc65-build.log" 2>&1
  stamp_set cc65 "$CC65_COMMIT"
}

do_llvm_mos() {
  stamp_ok llvm-mos "$LLVM_MOS_SHA256" && { log "llvm-mos up to date"; return; }
  local tb="$CACHE/llvm-mos-linux-$LLVM_MOS_VERSION.tar.xz"
  fetch "$LLVM_MOS_URL" "$tb" "$LLVM_MOS_SHA256"
  log "extracting llvm-mos $LLVM_MOS_VERSION"
  rm -rf "$PREFIX/llvm-mos"
  tar -C "$PREFIX" -xJf "$tb"
  stamp_set llvm-mos "$LLVM_MOS_SHA256"
}

do_acx() {
  stamp_ok acx "$ACX_SHA256" && { log "acx up to date"; return; }
  fetch "$ACX_URL" "$CACHE/acx-$ACX_VERSION" "$ACX_SHA256"
  install -m 0755 "$CACHE/acx-$ACX_VERSION" "$PREFIX/bin/acx"
  stamp_set acx "$ACX_SHA256"
}

do_tnfsd() {
  stamp_ok tnfsd "$TNFSD_COMMIT+$(cat "$ROOT"/third_party/patches/tnfsd/*.patch | sha256sum | cut -c1-16)" && { log "tnfsd up to date"; return; }
  git_at "$TNFSD_REPO" "$TNFSD_COMMIT" "$SRC/tnfsd"
  log "building tnfsd @ ${TNFSD_COMMIT:0:10}"
  git -C "$SRC/tnfsd" checkout -q -- .
  for p in "$ROOT"/third_party/patches/tnfsd/*.patch; do git -C "$SRC/tnfsd" apply "$p"; done
  # ENABLE_CHROOT=no: chroot needs root; we run unprivileged on a high port.
  # ATARI_BOOT_ASM= : skip the Atari-only boot sector (needs the xa assembler).
  make -C "$SRC/tnfsd/src" OS=LINUX ENABLE_CHROOT=no ATARI_BOOT_ASM= clean all >"$CACHE/tnfsd-build.log" 2>&1 || { tail -30 "$CACHE/tnfsd-build.log"; exit 1; }
  install -m 0755 "$SRC/tnfsd/bin/tnfsd" "$PREFIX/bin/tnfsd"
  stamp_set tnfsd "$TNFSD_COMMIT+$(cat "$ROOT"/third_party/patches/tnfsd/*.patch | sha256sum | cut -c1-16)"
}

do_iipix() {
  stamp_ok iipix "$IIPIX_COMMIT" && { log "ii-pix up to date"; return; }
  git_at "$IIPIX_REPO" "$IIPIX_COMMIT" "$SRC/ii-pix"
  log "creating ii-pix venv"
  rm -rf "$PREFIX/iipix-venv"
  python3 -m venv "$PREFIX/iipix-venv"
  "$PREFIX/iipix-venv/bin/pip" install -q -r "$ROOT/toolchains/iipix-requirements.txt" >"$CACHE/iipix-build.log" 2>&1 || { tail -30 "$CACHE/iipix-build.log"; exit 1; }
  (cd "$SRC/ii-pix" && CC="${CC:-gcc}" LDSHARED="${CC:-gcc} -shared" "$PREFIX/iipix-venv/bin/python" setup.py build_ext --inplace >>"$CACHE/iipix-build.log" 2>&1) || { tail -30 "$CACHE/iipix-build.log"; exit 1; }
  git -C "$SRC/ii-pix" checkout -q -- .
  for p in "$ROOT"/third_party/patches/ii-pix/*.patch; do git -C "$SRC/ii-pix" apply "$p"; done
  # One-time 192 MB RGB24 -> CAM16-UCS table (~40 s).
  [[ -f $SRC/ii-pix/data/rgb24_to_cam16ucs.npy ]] || (cd "$SRC/ii-pix" && "$PREFIX/iipix-venv/bin/python" precompute_conversion.py >>"$CACHE/iipix-build.log" 2>&1)
  stamp_set iipix "$IIPIX_COMMIT"
}

what=${1:-all}
case "$what" in
  cc65) do_cc65 ;; llvm-mos) do_llvm_mos ;; acx) do_acx ;; tnfsd) do_tnfsd ;; iipix) do_iipix ;;
  all) do_cc65; do_llvm_mos; do_acx; do_tnfsd; do_iipix ;;
  *) echo "unknown component: $what" >&2; exit 2 ;;
esac
log "done ($what)"
