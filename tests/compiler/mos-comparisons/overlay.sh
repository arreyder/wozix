#!/usr/bin/env bash
# Use the locally built clang and ld.lld with the original SDK headers and archives.
set -euo pipefail
cd "$(dirname "$0")/../../.."
if (( $# != 2 )); then
    echo "usage: $0 LLVM_BUILD_DIRECTORY NEW_SDK_DIRECTORY" >&2
    exit 2
fi
compiled=$(realpath "$1")
out=$(realpath -m "$2")
sdk=$(realpath toolchains/.install/llvm-mos)
test -x "$compiled/bin/clang"
test -x "$compiled/bin/lld"
mkdir -p "$(dirname "$out")"
mkdir "$out"
mkdir "$out/bin"

# Keep the C driver, linker and driver configuration lookup in one directory.
cp --reflink=auto "$compiled/bin/clang" "$compiled/bin/lld" "$out/bin/"
cp "$sdk/bin/mos-"*.cfg "$out/bin/"
ln -s lld "$out/bin/ld.lld"
for platform in sim common apple2; do
    ln -s clang "$out/bin/mos-$platform-clang"
done
# a2cc mounts this directory alone at /toolchain. Keep the pinned SDK
# runtime and tools inside that mount so its host paths are unnecessary.
for tool in llvm-ar llvm-nm llvm-objdump llvm-size mos-sim; do
    cp --reflink=auto -L "$sdk/bin/$tool" "$out/bin/$tool"
done
cp -a --reflink=auto "$sdk/lib" "$sdk/mos-platform" "$out/"
