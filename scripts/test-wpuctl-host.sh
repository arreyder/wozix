#!/bin/sh
# A2-1567: HOST loopback suite for /bin/wpuctl.
# Runs the wpuctl core against wpu_rp2350_bridge + wpu-runtime (plain and
# ASan/UBSan via the firmware Makefile), the existing test_wpu /
# wpu-runtime / wpu-bridge suites, and the guest binary's -h/--help
# exit-0 contract (host-compiled; help returns before any slot access).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

echo "== wpuctl loopback + test_wpu (plain + ASan/UBSan) =="
make -C firmware/wpu-rp2350 test

echo "== wpu-runtime + wpu-bridge (plain + ASan/UBSan) =="
make -C firmware/wpu-runtime test
( cd firmware/wpu-runtime && make test-asan )

echo "== wpuctl -h/--help exit 0 (host-compiled guest main) =="
mkdir -p build/wpuctl-host
cc -std=c11 -O2 -Wall -Wextra -Werror -Iapps/maux \
    apps/maux/wpuctl.c -o build/wpuctl-host/wpuctl_host
build/wpuctl-host/wpuctl_host -h >/dev/null
build/wpuctl-host/wpuctl_host --help >/dev/null
build/wpuctl-host/wpuctl_host -h | head -n 1

echo "== wpuctl slot-I/O single-bus-cycle check (A2-1571) =="
python3 -I -B scripts/check-wpuctl-slotio.py --self-test
if [ -f build/bin/maux-llvm/wpuctl.bin.elf ]; then
    python3 -I -B scripts/check-wpuctl-slotio.py
else
    echo "slotio: SKIP (build/bin/maux-llvm/wpuctl.bin.elf not built; run a2build-fast <root> wpuctl)"
fi

echo "== stage-preflight direct-image hint (A2-1571) =="
hint_out=$(mktemp)
. scripts/lib/stage-preflight.sh
stage_preflight_direct_image_hint "$(mktemp -d)" 2>"$hint_out" || true
grep -q "os/maux/build.sh patched" "$hint_out"
grep -q "third_party/src/maux" "$hint_out"
grep -q "MAUXPLAY.SYSTEM" "$hint_out"
rm -f "$hint_out"
echo "preflight hint: PASS"

echo "== stage-preflight clean-seed helper (A2-1572) =="
seed_src=$(mktemp -d)
seed_dst=$(mktemp -d)
mkdir -p "$seed_src/third_party/src/maux/.git/worktrees/wt" \
         "$seed_src/third_party/src/maux-patched/build"
printf 'pristine\n' > "$seed_src/third_party/src/maux/file.c"
printf 'junk\n' > "$seed_src/third_party/src/maux/.git/worktrees/wt/HEAD"
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build/play.po"
stage_preflight_seed_maux_tree "$seed_dst" "$seed_src"
test "$(cat "$seed_dst/third_party/src/maux/file.c")" = "pristine"
test "$(cat "$seed_dst/third_party/src/maux-patched/build/play.po")" = "patched"
test ! -e "$seed_dst/third_party/src/maux/.git"
test ! -e "$seed_dst/third_party/src/maux-patched/.git"
rm -rf "$seed_src" "$seed_dst"

# --git mode: real repo/worktree inside the destination, tip preserved,
# no .git pointer references the source root.
seed_src=$(mktemp -d)
seed_dst=$(mktemp -d)
mkdir -p "$seed_src/third_party/src/maux"
git -C "$seed_src/third_party/src/maux" init -q
git -C "$seed_src/third_party/src/maux" -c user.name=t -c user.email=t@t commit -q --allow-empty -m base
printf 'pristine\n' > "$seed_src/third_party/src/maux/file.c"
git -C "$seed_src/third_party/src/maux" add -A
git -C "$seed_src/third_party/src/maux" -c user.name=t -c user.email=t@t commit -qm base
git -C "$seed_src/third_party/src/maux" worktree add -q --detach \
    "$seed_src/third_party/src/maux-patched" HEAD
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build-marker"
mkdir -p "$seed_src/third_party/src/maux-patched/build"
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build/play.po"
git -C "$seed_src/third_party/src/maux-patched" add -A
git -C "$seed_src/third_party/src/maux-patched" -c user.name=t -c user.email=t@t commit -qm patched
tip=$(git -C "$seed_src/third_party/src/maux-patched" rev-parse HEAD)
stage_preflight_seed_maux_tree "$seed_dst" "$seed_src" --git
test "$(git -C "$seed_dst/third_party/src/maux-patched" rev-parse HEAD)" = "$tip"
test "$(cat "$seed_dst/third_party/src/maux-patched/build/play.po")" = "patched"
test "$(cat "$seed_dst/third_party/src/maux/file.c")" = "pristine"
# worktree gitfile + gitdir pointers must stay inside the destination
# (the clone's origin URL in .git/config legitimately names the source)
! grep -q "$seed_src" "$seed_dst/third_party/src/maux-patched/.git"
if [ -d "$seed_dst/third_party/src/maux/.git/worktrees" ]; then
    ! grep -rq "$seed_src" "$seed_dst/third_party/src/maux/.git/worktrees"
fi
rm -rf "$seed_src" "$seed_dst"
echo "clean-seed helper (--git mode): PASS"

echo "test-wpuctl-host: PASS"
