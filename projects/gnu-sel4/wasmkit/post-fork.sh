#!/bin/sh
# wasmkit/post-fork.sh: after build.sh, the programs that fork (dash) are relinked with the
# new runtime and given binaryen's asyncify, which lets the page unwind a process's stack and
# resume it in a copy for the child (TODO item 24, experiment 2; proc.js). The dev image's
# binaryen (120) cannot instrument code with exception handling (setjmp); 132 can, and is got
# with npm into build-wasm/tools the first time. Runs on the host (node, npm, debugfs).
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
P=$ROOT/projects/gnu-sel4
W=$P/build-wasm
IMAGE=${WASM_IMAGE:-gnu-sel4-dev-llvm:local}
if [ ! -f "$W/tools/node_modules/binaryen/bin/wasm-opt" ]; then
    mkdir -p "$W/tools"
    (cd "$W/tools" && npm install --silent binaryen@132)
fi
OPT="node $W/tools/node_modules/binaryen/bin/wasm-opt"

# dash again, linked with the new runtime
docker run --rm -u "$(id -u):$(id -g)" -v "$ROOT":/work -w /work/projects/gnu-sel4/build-wasm/dash \
    -e HOME=/tmp "$IMAGE" sh -c 'rm -f src/dash && make >make.log 2>&1 || { tail -20 make.log; exit 1; }'
for prog in dash:dash/src/dash:/bin/dash webdesk:kit/webdesk.wasm:/bin/webdesk; do
    name=${prog%%:*}; rest=${prog#*:}; src=$W/${rest%%:*}; dst=${rest#*:}
    llvm_strip=$(command -v llvm-strip || command -v llvm-objcopy || true)
    $OPT "$src" --enable-threads --enable-bulk-memory --enable-exception-handling --enable-mutable-globals --enable-sign-ext --enable-nontrapping-float-to-int --enable-multivalue --strip-debug --asyncify --pass-arg=asyncify-imports@env.wk_fork -O1 \
        -o "$W/kit/progs/$name.wasm"
    printf 'rm %s\nwrite %s %s\nsif %s mode 0100755\nsif %s uid 0\nsif %s gid 0\n' "$dst" "$W/kit/progs/$name.wasm" "$dst" "$dst" "$dst" "$dst" |
        debugfs -w -f - "$W/kit/part1.img" >/dev/null 2>&1
done
echo "post-fork: dash with asyncify installed"
