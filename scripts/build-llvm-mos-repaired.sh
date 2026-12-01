#!/usr/bin/env bash
# Build the qualified LLVM-MOS compiler: the pinned SDK's compiler
# revision plus the local CmpZero repair
# (third_party/patches/llvm-mos/0001-*.patch, docs/integration/
# llvm-mos-flag-repair.md), installed as toolchains/.install/llvm-mos-repaired.
# It reuses the pinned SDK (toolchains/.install/llvm-mos) for headers,
# libraries, mos-sim and binutils. About an hour on 16 cores.
#   scripts/build-llvm-mos-repaired.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd); cd "$ROOT"
. toolchains/versions.lock
W=build/compiler-repair; DEST=toolchains/.install/llvm-mos-repaired
mkdir -p "$W"
[ -x "$W/venv/bin/ninja" ] || { python3 -m venv "$W/venv"; "$W/venv/bin/pip" install -q "ninja==$LLVM_MOS_REPAIR_NINJA"; }
if [ ! -d "$W/llvm-project/.git" ]; then
  git init -q "$W/llvm-project"
  git -C "$W/llvm-project" fetch -q --depth=1 "$LLVM_MOS_REPAIR_SRC" "$LLVM_MOS_REPAIR_BASE"
  git -C "$W/llvm-project" checkout -q --detach FETCH_HEAD
  git -C "$W/llvm-project" -c user.name=apple2-lab -c user.email=apple2-lab@wozix.invalid \
    am -q "$ROOT/third_party/patches/llvm-mos/0001-stop-cmpzero-fold-across-value-writes.patch"
fi
test "$(git -C "$W/llvm-project" rev-parse HEAD^)" = "$LLVM_MOS_REPAIR_BASE"
echo "$LLVM_MOS_REPAIR_PATCH_SHA256  third_party/patches/llvm-mos/0001-stop-cmpzero-fold-across-value-writes.patch" | sha256sum -c --quiet
# Resolve host C/C++ compilers before prepending the 6502 cross toolchain to
# PATH; otherwise a bare "clang" in the CMake arguments resolves to
# toolchains/.install/llvm-mos/bin/clang and the host test compile fails.
HOST_CC="${HOST_CC:-$(command -v clang || true)}"
HOST_CXX="${HOST_CXX:-$(command -v clang++ || true)}"
if [ -z "$HOST_CC" ] || [ -z "$HOST_CXX" ]; then
  echo "error: host clang and clang++ are required in PATH" >&2
  exit 1
fi
# Resolve bare caller overrides with the pre-prepend PATH, then reject any
# compiler that still points into the 6502 cross toolchain.
if [ "${HOST_CC#/}" = "$HOST_CC" ]; then
  HOST_CC=$(command -v "$HOST_CC" || true)
fi
if [ "${HOST_CXX#/}" = "$HOST_CXX" ]; then
  HOST_CXX=$(command -v "$HOST_CXX" || true)
fi
if [ -z "$HOST_CC" ] || [ -z "$HOST_CXX" ]; then
  echo "error: host clang and clang++ are required in PATH" >&2
  exit 1
fi
CROSS_BIN=$(readlink -f "$PWD/toolchains/.install/llvm-mos/bin" 2>/dev/null || printf '%s\n' "$PWD/toolchains/.install/llvm-mos/bin")
for pair in "HOST_CC=$HOST_CC" "HOST_CXX=$HOST_CXX"; do
  name=${pair%%=*}
  path=${pair#*=}
  resolved=$(readlink -f "$path" 2>/dev/null || printf '%s\n' "$path")
  case "$resolved" in
    "$CROSS_BIN"|"$CROSS_BIN"/*)
      echo "error: $name resolves inside the llvm-mos cross toolchain ($path); set $name to the host clang/clang++" >&2
      exit 1
      ;;
  esac
done
export PATH="$PWD/$W/venv/bin:$PWD/toolchains/.install/llvm-mos/bin:$PATH"
cmake -S "$W/llvm-project/llvm" -B "$W/llvm-build" -G Ninja \
  -DCMAKE_C_COMPILER="$HOST_CC" -DCMAKE_CXX_COMPILER="$HOST_CXX" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS_RELEASE='-O0 -DNDEBUG' -DCMAKE_CXX_FLAGS_RELEASE='-O0 -DNDEBUG' \
  -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_TARGETS_TO_BUILD= -DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=MOS \
  -DLLVM_DEFAULT_TARGET_TRIPLE=mos-unknown-unknown -DLLVM_ENABLE_PROJECTS='clang;lld' \
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
  -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF \
  -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_PARALLEL_LINK_JOBS=1 -DLLVM_BUILD_TOOLS=OFF > "$W/cmake.log"
cmake --build "$W/llvm-build" -j "${LLVM_MOS_JOBS:-15}" --target llc FileCheck clang lld clang-resource-headers > "$W/build.log"
B="$W/llvm-build/bin"
"$B/llc" -mtriple=mos -mcpu=mos65c02 -run-pass=mos-late-opt -verify-machineinstrs -o - \
  "$W/llvm-project/llvm/test/CodeGen/MOS/late-opt-cmpzero-store.mir" |
  "$B/FileCheck" "$W/llvm-project/llvm/test/CodeGen/MOS/late-opt-cmpzero-store.mir"
rm -rf "$DEST.tmp"
tests/compiler/mos-comparisons/overlay.sh "$W/llvm-build" "$DEST.tmp"
rm -rf "$DEST"; mv "$DEST.tmp" "$DEST"
LLVM_MOS="$ROOT/$DEST/bin" python3 -I tests/compiler/mos-comparisons/run.py --require-correct
echo "installed $DEST ($("$DEST/bin/clang" --version | head -1))"
