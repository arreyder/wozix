#!/usr/bin/env bash
# Reproduce the maux v1.0 release disk from public source (maux "build tier":
# no ROMs, no emulator) and compare it byte-for-byte with the published image.
#
#   os/maux/build.sh [tools|clone|build|check|compare|all|patched|check-patched]   (default: all)
#   check: upstream gates on the PRISTINE clone; check-patched: on the patched stack
#   patched: apply third_party/patches/maux/*.patch in a worktree, build play.po
#
# Everything lands under toolchains/.install/maux-tools and third_party/src/maux
# (both git-ignored). Nothing is installed system-wide. See os/maux/README.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TOOLS="$ROOT/toolchains/.install/maux-tools"
SRC="$ROOT/toolchains/.src"
MAUX="$ROOT/third_party/src/maux"

MAUX_REPO=https://github.com/maux-os/maux.git
MAUX_TAG=v1.0
MAUX_COMMIT=599db109a251b7e774198aaeadbb632b77592975   # public tag; MANIFEST.json names
                                                       # 497b85b (not in the public history)
MERLIN_URL=https://github.com/lscharen/merlin32/archive/refs/tags/v1.1.10.tar.gz
MERLIN_SHA256=79e184ff8123cb406c09cef9ea04a5d9ea3a81dad324040e4b8a8eb04bac0b9a
# ACME 0.97 "Zem" = SourceForge SVN r266 (no git mirror carries it).
ACME_SVN='https://svn.code.sf.net/p/acme-crossass/code-0/!svn/bc/266/trunk/src'
ACME_SRC_SHA256=bbfcf087ea9196637d70e0c3085abc5150880c038f3271213ce8c703bdccea5e  # cat *.c *.h Makefile
RELEASE_IMG="$ROOT/third_party/cache/maux-1.0.po"

log() { printf '[maux] %s\n' "$*" >&2; }

tools() {
  mkdir -p "$TOOLS/bin" "$SRC"
  if ! { "$TOOLS/bin/merlin32" 2>&1 || true; } | grep -q v1.1.10; then
    log "building merlin32 v1.1.10"
    curl -fsSL -o "$SRC/merlin32-1.1.10.tar.gz" "$MERLIN_URL"
    echo "$MERLIN_SHA256  $SRC/merlin32-1.1.10.tar.gz" | sha256sum -c --status
    rm -rf "$SRC/merlin32-1.1.10" && tar -C "$SRC" -xzf "$SRC/merlin32-1.1.10.tar.gz"
    make -C "$SRC/merlin32-1.1.10/Source" >/dev/null 2>&1
    install -m 0755 "$SRC/merlin32-1.1.10/Source/merlin32" "$TOOLS/bin/"
  fi
  if ! "$TOOLS/bin/acme" --version 2>/dev/null | grep -q 'release 0.97'; then
    log "building ACME 0.97 (svn r266)"
    rm -rf "$SRC/acme-0.97" && mkdir -p "$SRC/acme-0.97"
    (cd "$SRC/acme-0.97"
     for f in $(curl -fsS "$ACME_SVN/" | grep -o 'href="[^"]*"' | sed 's/href="//;s/"$//' | grep -v '/$'); do
       curl -fsS -o "$f" "$ACME_SVN/$f"
     done
     [[ $(cat ./*.c ./*.h Makefile | sha256sum | cut -d' ' -f1) == "$ACME_SRC_SHA256" ]] || { echo "ACME source hash mismatch" >&2; exit 1; }
     make >/dev/null 2>&1)
    install -m 0755 "$SRC/acme-0.97/acme" "$TOOLS/bin/"
  fi
}

clone() {
  if [[ ! -d $MAUX/.git ]]; then git clone -q "$MAUX_REPO" "$MAUX"; fi
  if ! git -C "$MAUX" cat-file -e "${MAUX_COMMIT}^{commit}" 2>/dev/null; then
    git -C "$MAUX" fetch -q --tags origin
  fi
  git -C "$MAUX" checkout -q "$MAUX_COMMIT"
}

link_cached_deps() {
  local dir="$1"
  if [[ -L $dir/.deps && ! -f $dir/.deps/dependencies.mk ]]; then
    rm -f "$dir/.deps"
  fi
  if [[ -f $dir/.deps/dependencies.mk ]]; then
    return 0
  fi
  local cache="${A2_MAUX_DEPS_CACHE:-}"
  if [[ -z $cache || ! -f $cache/dependencies.mk || ! -f $cache/provisioned.json || ! -f $dir/dependencies.lock.json ]]; then
    return 0
  fi
  local want_sha got_sha
  want_sha=$(sha256sum "$dir/dependencies.lock.json" | awk '{print $1}')
  got_sha=$(python3 -I -B - "$cache/provisioned.json" <<'PY' 2>/dev/null || true
import json, sys
try:
    print(json.load(open(sys.argv[1], encoding="utf-8")).get("lock_sha256", ""))
except Exception:
    pass
PY
)
  if [[ -z $got_sha || $got_sha != "$want_sha" ]]; then
    log "maux-deps cache rejected (lock_sha256 mismatch: cache=${got_sha:-missing} want=$want_sha); falling back to bootstrap-deps"
    return 0
  fi
  if [[ -f $dir/scripts/check_dependencies.py ]]; then
    if ! PATH="$TOOLS/bin:$PATH" python3 "$dir/scripts/check_dependencies.py" --tier build --deps-root "$cache" >/dev/null 2>&1; then
      log "maux-deps cache rejected (check_dependencies.py failed for $cache); falling back to bootstrap-deps"
      return 0
    fi
  fi
  rm -rf "$dir/.deps"
  ln -s "$cache" "$dir/.deps"
  log "linked verified maux-deps cache: $cache (lock_sha256=${want_sha:0:12}...)"
}

mk() { PATH="$TOOLS/bin:$PATH" make -C "$MAUX" "$@"; }

# gh#47/A2-3933: offline CI vendor cache. Seed locked ProDOS/VALIDATE.PO
# artifacts from ${A2_VENDOR_CACHE:-/cache/vendor} before make runs its
# vendor-* targets (vendor-prodos fetches BOTH 2.5 and 2.4, so never set
# PRODOS_SRC_IMG globally here). The helper verifies every cached file's
# locked sha256 before an atomic copy and skips a missing cache cleanly.
seed_vendor_cache() {
  local dir="$1"
  [[ -f $dir/dependencies.lock.json ]] || return 0
  if ! python3 -I -B "$ROOT/scripts/seed-vendor-cache.py" \
      --maux-tree "$dir" --cache "${A2_VENDOR_CACHE:-/cache/vendor}"; then
    log "vendor-cache rejected a locked artifact; continuing with upstream vendor fetch"
  fi
}

# Local (not upstreamed) patches: third_party/patches/maux/*.patch, applied
# with `git am` in a separate worktree so the pristine clone keeps
# reproducing the release. Output: build/disks/maux-patched.po (play image).
PATCHED="$ROOT/third_party/src/maux-patched"
patched() {
  clone
  if [[ ! -d $PATCHED ]]; then
    git -C "$MAUX" worktree add -q --detach "$PATCHED" "$MAUX_COMMIT"
  fi
  git -C "$PATCHED" am --abort >/dev/null 2>&1 || true
  git -C "$PATCHED" checkout -q --detach "$MAUX_COMMIT"
  git -C "$PATCHED" -c user.name=apple2-lab -c user.email=apple2-lab@wozix.invalid \
    am -q "$ROOT"/third_party/patches/maux/*.patch
  local m=(make -C "$PATCHED")
  link_cached_deps "$PATCHED"
  seed_vendor_cache "$PATCHED"
  [[ -f $PATCHED/.deps/dependencies.mk ]] || PATH="$TOOLS/bin:$PATH" "${m[@]}" bootstrap-deps TIER=build
  PATH="$TOOLS/bin:$PATH" "${m[@]}" vendor-prodos vendor-merlin image play-image
  # The boot harness uses PT_HOLD below the first ProDOS I/O buffer.
  python3 -I "$ROOT/scripts/check-kernel-budget.py" "$PATCHED"
  mkdir -p "$ROOT/build/disks"
  cp "$PATCHED/build/play.po" "$ROOT/build/disks/maux-patched.po"
  python3 -I -B "$ROOT/scripts/patched-build-freshness.py" \
    --root "$ROOT" --patched "$PATCHED" --base-commit "$MAUX_COMMIT" --write-stamp
  log "patched play image: build/disks/maux-patched.po ($(git -C "$PATCHED" log --oneline "$MAUX_COMMIT"..HEAD | wc -l) local patches)"
}

build() {
  link_cached_deps "$MAUX"
  seed_vendor_cache "$MAUX"
  [[ -f $MAUX/.deps/dependencies.mk ]] || mk bootstrap-deps TIER=build
  mk check-deps
  mk vendor-prodos vendor-merlin
  mk image play-image full-image
}

check() {
  # maux's own ROM-free gate sweep against pristine v1.0 ($MAUX), NOT our
  # patches (use check-patched). Known v1.0 results on this host: 25 PASS,
  # 4 FAIL (see os/maux/README.md).
  mk -k check-all-host || true
}

compare() {
  [[ -f $RELEASE_IMG ]] || "$ROOT/scripts/fetch-third-party.sh"
  local built="$MAUX/build/full.po" n
  n=$(stat -c %s "$built")
  if cmp -s "$built" <(head -c "$n" "$RELEASE_IMG") && [[ -z $(tail -c +$((n + 1)) "$RELEASE_IMG" | tr -d '\0') ]]; then
    log "REPRODUCED: build/full.po == maux-1.0.po (first $n bytes; release pad block is zeros)"
  else
    log "MISMATCH between source build and release image"; return 1
  fi
}

# check-all-host on the PATCHED tree (the exact third_party/patches/maux
# stack), not the pristine clone that `check` uses. Fails on any gate
# outside the four documented stock failures. Report: build/reports/
# maux-check-patched.txt (one "gate PASS|FAIL" line per gate).
KNOWN_FAIL="check-host-sweep check-dialect check-stagebin check-e2e-host"
check_patched() {
  patched
  local report="$ROOT/build/reports/maux-check-patched.txt" log="$ROOT/build/reports/maux-check-patched.log"
  mkdir -p "$ROOT/build/reports"
  PATH="$TOOLS/bin:$PATH" make -C "$PATCHED" -k check-all-host >"$log" 2>&1 || true
  grep -E '^check-[^ ]+ +(PASS|FAIL|SKIP)' "$log" | sort -u | awk '{print $1, $2}' >"$report"
  local unexpected
  unexpected=$(awk '$2 == "FAIL" {print $1}' "$report" | while read -r g; do
    [[ " $KNOWN_FAIL " == *" $g "* ]] || echo "$g"; done)
  log "patched check-all-host: $(grep -c ' PASS' "$report") pass, $(grep -c ' FAIL' "$report") fail ($(echo $KNOWN_FAIL | wc -w) known)"
  if [[ -n $unexpected ]]; then
    log "UNEXPECTED failures on the patched stack: $(echo $unexpected)"
    return 1
  fi
}

case "${1:-all}" in
  tools) tools ;; clone) clone ;; build) build ;; check) check ;; compare) compare ;;
  link-deps) link_cached_deps "${2:?dir required}" ;;
  patched) tools; patched ;;
  check-patched) tools; check_patched ;;
  all) tools; clone; build; compare ;;
  *) echo "usage: $0 [tools|clone|build|check|compare|link-deps <dir>|all|patched|check-patched]" >&2; exit 2 ;;
esac
