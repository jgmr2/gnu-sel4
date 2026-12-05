#!/bin/sh
# wasmkit/serve.sh [port]: serves build-wasm/kit with the headers shared memory needs.
# SPDX-License-Identifier: BSD-2-Clause
cd "$(dirname "$0")/.." || exit 1
exec python3 wasmkit/serve.py build-wasm/kit "${1:-8099}"
