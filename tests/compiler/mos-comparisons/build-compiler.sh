#!/usr/bin/env bash
# Configure and build an isolated LLVM-MOS checkout with the local patch applied.
set -euo pipefail
cd "$(dirname "$0")/../../.."
if (( $# != 2 )); then
    echo "usage: $0 PATCHED_LLVM_SOURCE BUILD_DIRECTORY" >&2
    exit 2
fi
src=$(realpath "$1")
dest=$(realpath -m "$2")
ninja=$(command -v ninja)
sdk=$(realpath toolchains/.install/llvm-mos)
git -C "$src" cat-file -e 'a40207a371b60ff787ece46817d9c0f62eada719^{commit}'
git -C "$src" apply --reverse --check "$PWD/third_party/patches/llvm-mos/0001-stop-cmpzero-fold-across-value-writes.patch"
export PATH="$sdk/bin:$PATH"

cmake -S "$src/llvm" -B "$dest" -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$ninja" -DCMAKE_C_COMPILER=/usr/bin/clang \
    -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE='-O0 -DNDEBUG' -DCMAKE_CXX_FLAGS_RELEASE='-O0 -DNDEBUG' \
    -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_USE_LINKER=lld \
    -DLLVM_TARGETS_TO_BUILD= -DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=MOS \
    -DLLVM_DEFAULT_TARGET_TRIPLE=mos-unknown-unknown -DLLVM_ENABLE_PROJECTS='clang;lld' \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
    -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DLLVM_INCLUDE_DOCS=OFF -DLLVM_ENABLE_BINDINGS=OFF \
    -DLLVM_PARALLEL_LINK_JOBS=1 -DLLVM_BUILD_TOOLS=OFF
cmake --build "$dest" -j "${LLVM_MOS_JOBS:-15}" --target \
    llc FileCheck llvm-config not count llvm-mc llvm-objdump llvm-readobj \
    split-file llvm-as llvm-dis llvm-nm llvm-reduce opt llvm-ar llvm-dwarfdump llvm-objcopy yaml2obj obj2yaml \
    clang lld clang-resource-headers
ln -sfn llvm-readobj "$dest/bin/llvm-readelf"
