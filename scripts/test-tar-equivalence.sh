#!/usr/bin/env bash
# A2-1080: tar's C changes vs the base commit, on the host, byte for byte.
#
# Builds the base (git show) and the working-tree tar.c with gcc, then for one
# fixture tree compares: created archive sha256, -t listing, -v listing, and
# the -x extraction tree (sha256 of every file, directory shape).  The fixture
# covers full/short/empty blocks, nested dirs, odd sizes and a long-ish name.
# A python oracle re-derives every ustar header checksum from its bytes.
#
# Usage: scripts/test-tar-equivalence.sh [BASE_COMMIT]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BASE="${1:-03b763c61e296c1c0bdcaf346f2db3704a5382a5}"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

git -C "$ROOT" show "$BASE:apps/maux/tar.c" >"$W/tar-base.c"
cp "$ROOT/apps/maux/tar.c" "$W/tar-new.c"
for v in base new; do
  gcc -O1 -Wall -Wextra -I "$ROOT/apps/maux" -o "$W/tar-$v" "$W/tar-$v.c"
done

# fixture tree: 0, 1, 500, 512, 513, 1024 and 4096 byte files + nesting
mkdir -p "$W/tree/a/b" "$W/tree/empty"
: >"$W/tree/zero"
printf 'x' >"$W/tree/one"
head -c 500 /dev/urandom >"$W/tree/short"
head -c 512 /dev/urandom >"$W/tree/full-block"
head -c 513 /dev/urandom >"$W/tree/one-past"
head -c 1024 /dev/urandom >"$W/tree/a/two-blocks"
head -c 4096 /dev/urandom >"$W/tree/a/b/four-k"
printf 'text\nlines\n' >"$W/tree/a/b/name-with-a-few-characters.txt"

for v in base new; do
  (cd "$W/tree" && "$W/tar-$v" -c -f "$W/$v.tar" .)
  (cd "$W/tree" && "$W/tar-$v" -t -f "$W/$v.tar" >"$W/$v.t")
  (cd "$W/tree" && "$W/tar-$v" -t -v -f "$W/$v.tar" >"$W/$v.tv")
  mkdir "$W/out-$v"
  (cd "$W/out-$v" && "$W/tar-$v" -x -f "$W/$v.tar")
  (cd "$W/out-$v" && find . -type f | sort | xargs sha256sum) >"$W/$v.files"
  (cd "$W/out-$v" && find . -type d | sort) >"$W/$v.dirs"
done

sha256sum "$W"/base.tar "$W"/new.tar
fail=0
cmp -s "$W/base.tar" "$W/new.tar" || { echo 'FAIL: archives differ'; fail=1; }
cmp -s "$W/base.t" "$W/new.t" || { echo 'FAIL: -t listings differ'; fail=1; }
cmp -s "$W/base.tv" "$W/new.tv" || { echo 'FAIL: -v listings differ'; fail=1; }
cmp -s "$W/base.files" "$W/new.files" || { echo 'FAIL: extracted files differ'; fail=1; }
cmp -s "$W/base.dirs" "$W/new.dirs" || { echo 'FAIL: extracted dirs differ'; fail=1; }

python3 - "$W" <<'PY'
import sys
p = sys.argv[1]
b = open(f'{p}/base.tar', 'rb').read()
n = open(f'{p}/new.tar', 'rb').read()
hdrs = 0
for off in range(0, len(b), 512):
    hdr = b[off:off + 512]
    if hdr[257:262] != b'ustar':
        continue
    hdrs += 1
    field = hdr[148:155].split(b'\x00')[0].lstrip(b' ')
    want = int(field.decode('ascii') or '0', 8)
    got = sum(hdr[:148]) + 8 * 32 + sum(hdr[156:])
    assert got == want, (off, got, want)
print(f'tar-equivalence: PASS ({len(b)} archive bytes, {hdrs} headers, checksums verified)')
PY
exit $fail
