#!/bin/sh
# wasmkit/build.sh <out-dir>: the browser port (TODO item 24): GNU/seL4's components compiled to
# WebAssembly, run by wasmkit (Microkit's API on Web Workers). The RAM disk of fs_ext2 is made
# here (make-rootfs.sh: the accounts, /etc and the wasm32 programs), not taken from a disk.
# Run inside the dev image (clang, wasm-ld, debugfs; wasmkit/make.sh does it): the generated
# syscall tables come from build/ (any build of this tree: they are the protocol's numbers) and
# the sources of the dependencies from $DEPS (/deps in the image). Serve <out-dir> with
# wasmkit/serve.py (COOP/COEP: shared memory). system.json: posix_server (1b); bench.json
# (?system=bench): experiment 1a.
#
# The one shared memory, laid out by hand for now: layout.h (and system.json, bench.json).
# Each component is linked at its base (--global-base).
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
POSIX=$(dirname "$HERE")
OUT=$1
GEN=${GEN:-$POSIX/build}                        # syscall_nr.h, syscall_names.h, rt_sysmap.h
DEPS=${DEPS:-/deps}
TP=${TP:-$DEPS/third_party}
[ -f "$GEN/rt_sysmap.h" ] || { echo "build.sh: no $GEN/rt_sysmap.h: build the tree once (make image)" >&2; exit 1; }
export GEN TP
SDDF=${SDDF:-$DEPS/libvmm/dep/sddf}
mkdir -p "$OUT"
CFLAGS="--target=wasm32 -O2 -g -matomics -mbulk-memory -ffreestanding -nostdlib -fno-builtin-printf
    -Wall -Wno-unused-function -I$HERE/include -I$POSIX/include -I$SDDF/include -I$SDDF/include/microkit
    -I$SDDF/include/sddf/util/custom_libc -DFS_RAMDISK"
LDFLAGS="--no-entry --import-memory --shared-memory --max-memory=1073741824
    --export=__heap_base --export=__data_end"

pd() {   # pd <name> <base> <exported setvars> <sources>...
    name=$1 base=$2 vars=$3; shift 3
    objs=""
    for src in "$@"; do
        o="$OUT/$name-$(basename "$src" .c).o"
        # shellcheck disable=SC2086
        clang $CFLAGS -c "$src" -o "$o"
        objs="$objs $o"
    done
    exports=""
    for v in $vars; do exports="$exports --export=$v"; done
    # shellcheck disable=SC2086
    wasm-ld $LDFLAGS -z stack-size="${STACK:-65536}" --global-base="$((base))" $exports $objs -o "$OUT/$name.wasm"
    # LIMIT: where the next region starts; past it, the stack would write over that region
    if [ -n "${LIMIT:-}" ]; then
        end=$(llvm-nm "$OUT/$name.wasm" | awk '$3 == "__heap_base" { print $1 }')
        [ $((0x$end)) -le $((LIMIT)) ] || { echo "$name: data and stack end at 0x$end, past $LIMIT" >&2; exit 1; }
    fi
}
LIBC=$HERE/libc.c
pd fs_ext2 0x01000000 "fs_buf ramdisk_start ramdisk_end" "$POSIX/fs/ext2/fs_ext2.c" "$HERE/wasmkit.c" "$LIBC"
pd bench 0x03000000 "fs_buf" "$HERE/bench.c" "$HERE/wasmkit.c" "$LIBC"
pd console 0x02000000 "" "$HERE/console.c" "$HERE/wasmkit.c" "$LIBC"
pd timer 0x02400000 "" "$HERE/timer.c" "$HERE/wasmkit.c" "$LIBC"
# posix_server: all of it but mem.c (mem_wasm.c instead), the VM bridge, the network and
# Microkit's main loop (wasmkit's); the syscall tables the ARM build generated
SRV=""
for f in "$POSIX"/server/*.c; do
    case $f in */memcpy.c|*/microkit_main.c|*/mem.c) continue;; esac
    SRV="$SRV $f"
done
CFLAGS="$CFLAGS -I$GEN -DNO_NETSTACK -DNO_ACPI_POWEROFF ${SRV_FLAGS:-}" \
STACK=1048576 LIMIT=0x04000000 pd posix_server 0x03000000 "fs_buf exec_buf proc_bufs fb_base fb_ipc_vaddr" $SRV "$HERE/server_conf.c" \
    "$HERE/wasmkit.c" "$LIBC" "$SDDF/util/printf.c"
rm -f "$OUT"/*.o

# Programs: the sysroot (musl for wasm32, the runtime, sel4-cc), then init and a test (hello)
"$HERE/build-sysroot.sh" "$OUT/../sysroot" >/dev/null
for p in init hello fbtest pt; do "$OUT/../sysroot/bin/sel4-cc" -O2 "$HERE/$p.c" -o "$OUT/$p.wasm"; done

# The desktop: the compositor's window manager and shell with the programs in one process
# (apps/webdesk); each program's main under its own name
D="$HERE/.."
WD="$OUT/webdesk-obj"; mkdir -p "$WD"
CC="$OUT/../sysroot/bin/sel4-cc"
WFLAGS="-O2 -DWEBDESK -DUI_EMBED -I$D/apps/compositor -I$D/desktop -I$D/console -I$D/include -I$GEN"
for f in apps/compositor/main apps/compositor/wm apps/compositor/render apps/compositor/shell \
         apps/webdesk/embed apps/webdesk/webterm console/term desktop/gfx desktop/theme desktop/ui console/keymap console/layouts apps/files/fsops; do
    "$CC" $WFLAGS -c "$D/$f.c" -o "$WD/$(basename "$f").o"
done
"$CC" $WFLAGS -Dmain=files_main -c "$D/apps/files/files.c" -o "$WD/files.o"
"$CC" $WFLAGS -Dmain=settings_main -c "$D/apps/settings/settings.c" -o "$WD/settings.o"
"$CC" -O2 "$WD"/*.o -o "$OUT/webdesk.wasm"
rm -rf "$WD"

# The RAM disk: /etc, the homes, the accounts (x / holamundo), then the programs below
"$HERE/make-rootfs.sh" "$OUT/part1.img" "${ROOTFS_MB:-64}"
# The programs built for wasm32: /sbin/init, /bin/hello, and the ports when they are built
# (SEL4_HOST=wasm32-linux-musl with their port scripts, in build-wasm/<port>), without their
# debug information
install_prog() {   # install_prog <file> <path>
    printf 'rm %s\nwrite %s %s\nsif %s mode 0100755\nsif %s uid 0\nsif %s gid 0\n' "$2" "$1" "$2" "$2" "$2" "$2" |
        debugfs -w -f - "$OUT/part1.img" >/dev/null 2>&1
}
install_prog "$OUT/init.wasm" /sbin/init
install_prog "$OUT/hello.wasm" /bin/hello
install_prog "$OUT/fbtest.wasm" /bin/fbtest
install_prog "$OUT/pt.wasm" /bin/pt
install_prog "$OUT/webdesk.wasm" /bin/webdesk
PS=procps/inst/usr/local/bin NC=ncurses/inst/usr/bin
for p in coreutils/src/coreutils:/bin/coreutils dash/src/dash:/bin/dash vim/src/vim:/bin/vim \
         $(for b in ps top free uptime pgrep pkill pidof watch vmstat pwdx tload; do echo "$PS/$b:/bin/$b"; done) \
         $(for b in clear tput reset tset infocmp tic toe tabs; do echo "$NC/$b:/bin/$b"; done); do
    [ -f "$OUT/../${p%%:*}" ] || continue
    mkdir -p "$OUT/progs"
    llvm-objcopy --strip-debug "$OUT/../${p%%:*}" "$OUT/progs/$(basename "${p%%:*}").wasm"
    install_prog "$OUT/progs/$(basename "${p%%:*}").wasm" "${p##*:}"
done
# /bin/sh is dash; coreutils is one multi-call binary, each tool a link to it
{
    echo "symlink /bin/sh dash"
    for t in ls cat cp mv rm mkdir rmdir ln echo pwd touch chmod chown head tail wc sort uniq tr cut \
             date env id whoami uname sleep true false test basename dirname du df stat tee seq printf \
             yes od md5sum sha256sum; do
        echo "symlink /bin/$t coreutils"
    done
} | debugfs -w -f - "$OUT/part1.img" >/dev/null 2>&1
date +%s > "$OUT/build-id"   # the persisted disk is of one build (site/persist.js)
cp "$TP/xterm-5.5.0/lib/xterm.js" "$TP/xterm-5.5.0/css/xterm.css" "$OUT/"   # no third party's CDN
cp "$HERE/site/index.html" "$HERE/site/wasmkit.js" "$HERE/site/worker.js" "$HERE/site/proc.js" "$HERE/site/telemetry.js" "$HERE/site/persist.js" \
    "$HERE/system.json" "$HERE/bench.json" "$OUT/"
ls -la "$OUT"
