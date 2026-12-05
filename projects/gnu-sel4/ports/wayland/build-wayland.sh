#!/bin/sh
# libwayland (server + client) and xdg-shell protocol for GNU/seL4 (static).
#   usage: build-wayland.sh <wayland-src> <build-dir> <sysroot>
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
SRC=$(cd "$1" && pwd); BUILD=$2; SYSROOT=$(cd "$3" && pwd)
GEN=$(cd "$(dirname "$0")/gen" && pwd)
CC="$SYSROOT/bin/sel4-cc"

mkdir -p "$BUILD"; BUILD=$(cd "$BUILD" && pwd)
. "$(dirname "$0")/../port-lib.sh"
if port_prepare "$SRC" "$BUILD" "$SYSROOT/lib/libffi.a"; then
    cat > "$BUILD/config.h" <<'EOF'
#define PACKAGE_VERSION "1.23.0"
#define HAVE_ACCEPT4 1
#define HAVE_MEMFD_CREATE 1
#define HAVE_MKOSTEMP 1
#define HAVE_POSIX_FALLOCATE 1
#define HAVE_STRNDUP 1
EOF
    sed -e 's/@WAYLAND_VERSION_MAJOR@/1/' \
        -e 's/@WAYLAND_VERSION_MINOR@/23/' \
        -e 's/@WAYLAND_VERSION_MICRO@/0/' \
        -e 's/@WAYLAND_VERSION@/1.23.0/' \
        src/wayland-version.h.in > "$BUILD/src/wayland-version.h"
    cp "$GEN"/wayland-*.c "$GEN"/wayland-*.h "$BUILD/src/"
    cp "$GEN"/xdg-shell-*.c "$GEN"/xdg-shell-*.h "$BUILD/src/"
fi

CFLAGS="-O2 -Wall -Wno-unused-parameter -include $BUILD/config.h -I$BUILD -I$BUILD/src -I$SYSROOT/include"
COMMON="src/wayland-util.c src/connection.c src/wayland-os.c src/wayland-protocol.c"
SERVER="src/wayland-server.c src/wayland-shm.c src/event-loop.c"
CLIENT="src/wayland-client.c"

for f in $COMMON $SERVER $CLIENT src/xdg-shell-protocol.c; do
    obj="$BUILD/$(basename "$f" .c).o"
    "$CC" $CFLAGS -c "$BUILD/$f" -o "$obj"
done

llvm-ar rcs "$SYSROOT/lib/libwayland-server.a" \
    "$BUILD/wayland-util.o" "$BUILD/connection.o" "$BUILD/wayland-os.o" "$BUILD/wayland-protocol.o" \
    "$BUILD/wayland-server.o" "$BUILD/wayland-shm.o" "$BUILD/event-loop.o"
llvm-ar rcs "$SYSROOT/lib/libwayland-client.a" \
    "$BUILD/wayland-util.o" "$BUILD/connection.o" "$BUILD/wayland-os.o" "$BUILD/wayland-protocol.o" \
    "$BUILD/wayland-client.o"
llvm-ar rcs "$SYSROOT/lib/libxdg-shell.a" "$BUILD/xdg-shell-protocol.o"

cp "$BUILD/src/wayland-util.h" "$BUILD/src/wayland-version.h" \
   "$BUILD/src/wayland-server.h" "$BUILD/src/wayland-server-core.h" "$BUILD/src/wayland-server-protocol.h" \
   "$BUILD/src/wayland-client.h" "$BUILD/src/wayland-client-core.h" "$BUILD/src/wayland-client-protocol.h" \
   "$BUILD/src/xdg-shell-client-protocol.h" "$BUILD/src/xdg-shell-server-protocol.h" \
   "$SYSROOT/include/"

echo "wayland: libwayland-server.a, libwayland-client.a, libxdg-shell.a"
port_done
