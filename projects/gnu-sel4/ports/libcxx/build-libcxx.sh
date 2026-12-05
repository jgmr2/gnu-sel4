#!/usr/bin/env bash
# Build static libunwind + libc++abi + libc++ for GNU/seL4 (x86_64-linux-musl).
# Usage: build-libcxx.sh <llvm-project-src> <build-dir> <sysroot>
set -euo pipefail

SRC="$(cd "$1" && pwd)"
OUT="$2"
SYSROOT="$(cd "$3" && pwd)"
ARCH="$(cat "$SYSROOT/arch" 2>/dev/null || echo x86_64)"
TARGET="${ARCH}-linux-musl"

if [ -f "$OUT/.built" ]; then
    exit 0
fi

CC_BIN="clang"
CXX_BIN="clang++"
RES_INC="$($CC_BIN --target="$TARGET" -print-resource-dir)/include"
COMMON_FLAGS="--target=$TARGET -O2 -fno-pic -fno-stack-protector -ffunction-sections -fdata-sections -nostdinc -isystem $SYSROOT/include -isystem $RES_INC"
[ "$ARCH" = aarch64 ] && COMMON_FLAGS="$COMMON_FLAGS -mstrict-align"

mkdir -p "$SYSROOT/include/linux"
cat > "$SYSROOT/include/linux/futex.h" << 'EOF'
#pragma once
#define FUTEX_WAIT         0
#define FUTEX_WAKE         1
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_WAIT_PRIVATE (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)
EOF

rm -rf "$OUT"
mkdir -p "$OUT"

cmake -G Ninja -S "$SRC/runtimes" -B "$OUT" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR="$ARCH" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_COMPILER="$CC_BIN" \
    -DCMAKE_CXX_COMPILER="$CXX_BIN" \
    -DCMAKE_AR="$(command -v llvm-ar)" \
    -DCMAKE_RANLIB="$(command -v llvm-ranlib)" \
    -DCMAKE_C_FLAGS="$COMMON_FLAGS" \
    -DCMAKE_CXX_FLAGS="$COMMON_FLAGS" \
    -DCMAKE_ASM_FLAGS="$COMMON_FLAGS" \
    -DCMAKE_C_COMPILER_TARGET="$TARGET" \
    -DCMAKE_CXX_COMPILER_TARGET="$TARGET" \
    -DCMAKE_ASM_COMPILER_TARGET="$TARGET" \
    -DCMAKE_INSTALL_PREFIX="$SYSROOT" \
    -DLLVM_ENABLE_RUNTIMES="libunwind;libcxxabi;libcxx" \
    -DLIBUNWIND_ENABLE_SHARED=OFF \
    -DLIBUNWIND_ENABLE_STATIC=ON \
    -DLIBUNWIND_ENABLE_THREADS=ON \
    -DLIBCXXABI_ENABLE_SHARED=OFF \
    -DLIBCXXABI_ENABLE_STATIC=ON \
    -DLIBCXXABI_USE_LLVM_UNWINDER=ON \
    -DLIBCXXABI_ENABLE_THREADS=ON \
    -DLIBCXX_ENABLE_SHARED=OFF \
    -DLIBCXX_ENABLE_STATIC=ON \
    -DLIBCXX_HAS_MUSL_LIBC=ON \
    -DLIBCXX_ENABLE_THREADS=ON \
    -DLIBCXX_ENABLE_MONOTONIC_CLOCK=ON \
    -DLIBCXX_INCLUDE_BENCHMARKS=OFF \
    -DLIBCXX_INCLUDE_TESTS=OFF \
    -DLIBCXXABI_INCLUDE_TESTS=OFF \
    -DLIBUNWIND_INCLUDE_TESTS=OFF

ninja -C "$OUT" unwind cxxabi cxx
ninja -C "$OUT" install-unwind install-cxxabi install-cxx
touch "$OUT/.built"
echo "libcxx installed in $SYSROOT"
