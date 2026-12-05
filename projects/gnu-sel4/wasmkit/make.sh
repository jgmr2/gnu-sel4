#!/bin/sh
# wasmkit/make.sh [build.sh's arguments]: builds the browser port in the dev image (clang with
# wasm32, wasm-ld, binaryen, e2fsprogs) into build-wasm/kit. From the repository's root or
# anywhere; the image is gnu-sel4-dev-llvm:local (or WASM_IMAGE), with the dependencies in /deps.
#   wasmkit/make.sh            build-wasm/kit
#   wasmkit/serve.sh [port]    serve it (http://localhost:8099)
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
IMAGE=${WASM_IMAGE:-gnu-sel4-dev-llvm:local}
mkdir -p "$ROOT/projects/gnu-sel4/build-wasm"
docker run --rm -i -u "$(id -u):$(id -g)" -v "$ROOT":/work -w /work/projects/gnu-sel4 \
    -e HOME=/tmp -e GEN=/work/projects/gnu-sel4/build -e DEPS=/deps \
    "$IMAGE" sh wasmkit/build.sh /work/projects/gnu-sel4/build-wasm/kit "$@"
"$(dirname "$0")/post-fork.sh"
