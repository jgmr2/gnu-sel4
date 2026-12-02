#!/bin/sh
# libffi for GNU/seL4 (static, no executable trampolines).
#   usage: build-libffi.sh <libffi-source> <build-dir> <sysroot>
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
SRC=$(cd "$1" && pwd); BUILD=$2; SYSROOT=$(cd "$3" && pwd)
CC="$SYSROOT/bin/sel4-cc"

mkdir -p "$BUILD"; BUILD=$(cd "$BUILD" && pwd)
. "$(dirname "$0")/../port-lib.sh"
if port_prepare "$SRC" "$BUILD"; then
./configure --host=${SEL4_HOST:-aarch64-linux-musl} CC="$CC" CFLAGS="-O2" \
    AR=llvm-ar RANLIB=llvm-ranlib \
    --prefix="$SYSROOT" --disable-shared --enable-static \
    --disable-docs --disable-multi-os-directory --disable-exec-static-tramp \
    >configure.log 2>&1 || { tail -30 configure.log; exit 1; }
fi
make -j"$(nproc)" >make.log 2>&1 || { tail -30 make.log; exit 1; }
make install >install.log 2>&1 || { tail -20 install.log; exit 1; }
echo "libffi: $SYSROOT/lib/libffi.a"
port_done
