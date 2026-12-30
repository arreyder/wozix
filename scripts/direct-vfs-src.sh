#!/usr/bin/env bash
# direct-vfs-src.sh DIR -- the pinned Bank-59 VFS sources (f16211d6 with
# os/maux/vfs/b59-patches, then os/maux/direct/vfs) as plain files in DIR.
# A2-879.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=${1:?usage: direct-vfs-src.sh DIR}
BASE=f16211d6
rm -rf "$DIR"
mkdir -p "$DIR"
git -C "$ROOT" archive "$BASE" os/maux/vfs scripts | tar -x -C "$DIR"
# Shared safety fixes first, followed by direct-only optimizations.
for p in "$ROOT"/os/maux/vfs/b59-patches/0*.patch "$ROOT"/os/maux/direct/vfs/0*.patch; do
    patch -s -p1 -d "$DIR" <"$p" || { echo "direct-vfs-src: $p does not apply" >&2; exit 1; }
done
