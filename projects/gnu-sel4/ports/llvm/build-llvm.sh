#!/usr/bin/env bash
# Build native clang + lld for GNU/seL4 (MinSizeRel, X86 target).
# Usage: build-llvm.sh <llvm-project-src> <build-dir> <sysroot>
set -euo pipefail

SRC="$(cd "$1" && pwd)"
OUT="$2"
SYSROOT="$(cd "$3" && pwd)"
ARCH="$(cat "$SYSROOT/arch" 2>/dev/null || echo x86_64)"
TARGET="${ARCH}-linux-musl"

if [ -f "$OUT/.built" ]; then
    exit 0
fi

HOST_OUT="${OUT}-host"
if [ ! -x "$HOST_OUT/bin/clang-tblgen" ]; then
    mkdir -p "$HOST_OUT"
    cmake -G Ninja -S "$SRC/llvm" -B "$HOST_OUT" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ \
        -DLLVM_ENABLE_PROJECTS="clang" \
        -DLLVM_TARGETS_TO_BUILD=X86 \
        -DLLVM_INCLUDE_TESTS=OFF \
        -DLLVM_INCLUDE_BENCHMARKS=OFF \
        -DLLVM_INCLUDE_EXAMPLES=OFF \
        -DCLANG_INCLUDE_TESTS=OFF
    ninja -C "$HOST_OUT" llvm-tblgen clang-tblgen
fi

TARGET_OUT="${OUT}-target"
mkdir -p "$TARGET_OUT" "$OUT/bin"
cmake -G Ninja -S "$SRC/llvm" -B "$TARGET_OUT" \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_CROSSCOMPILING=True \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR="$ARCH" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_COMPILER="$SYSROOT/bin/sel4-cc" \
    -DCMAKE_CXX_COMPILER="$SYSROOT/bin/sel4-c++" \
    -DCMAKE_AR="$(command -v llvm-ar)" \
    -DCMAKE_RANLIB="$(command -v llvm-ranlib)" \
    -DCMAKE_C_FLAGS="-O2" \
    -DCMAKE_CXX_FLAGS="-O2 -std=c++17" \
    -DCMAKE_EXE_LINKER_FLAGS="-Wl,-s" \
    -DLLVM_TABLEGEN="$HOST_OUT/bin/llvm-tblgen" \
    -DCLANG_TABLEGEN="$HOST_OUT/bin/clang-tblgen" \
    -DLLVM_HOST_TRIPLE="$TARGET" \
    -DLLVM_DEFAULT_TARGET_TRIPLE="$TARGET" \
    -DLLVM_TARGET_ARCH=X86 \
    -DLLVM_TARGETS_TO_BUILD=X86 \
    -DLLVM_ENABLE_PROJECTS="clang;lld" \
    -DLLVM_ENABLE_THREADS=ON \
    -DLLVM_ENABLE_PIC=OFF \
    -DLLVM_ENABLE_TERMINFO=OFF \
    -DLLVM_ENABLE_ZLIB=OFF \
    -DLLVM_ENABLE_ZSTD=OFF \
    -DLLVM_ENABLE_LIBXML2=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF \
    -DLLVM_INCLUDE_TESTS=OFF \
    -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DLLVM_INCLUDE_DOCS=OFF \
    -DLLVM_INCLUDE_UTILS=OFF \
    -DCLANG_ENABLE_ARCMT=OFF \
    -DCLANG_ENABLE_STATIC_ANALYZER=OFF \
    -DCLANG_INCLUDE_TESTS=OFF \
    -DLLD_INCLUDE_TESTS=OFF

ninja -C "$TARGET_OUT" clang lld
llvm-strip -o "$OUT/bin/clang" "$TARGET_OUT/bin/clang-18"
llvm-strip -o "$OUT/bin/lld" "$TARGET_OUT/bin/lld"
touch "$OUT/.built"
ls -lh "$OUT/bin/clang" "$OUT/bin/lld"
