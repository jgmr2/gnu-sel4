#!/bin/sh
# Builds seL4 for x86_64_generic exactly as the Microkit 2.3.1 SDK does (build_sdk.py: the same
# options, seL4 6e7c3b73 = 16.0.0, the manifest's commit for Microkit ec86afd), with variants, for
# measuring (docs/roadmap.md). The SDK in the image is never touched.
#   tools/sel4-kernel.sh OUT_DIR [pcid] [smp] [idle-poll] [release]
#     pcid       KernelSupportPCID=ON (the SDK has it off: CPUs without PCID; ~14% off a syscall here)
#     smp        the smp-debug variant (16 nodes, one domain)
#     idle-poll  the idle thread spins (pause) instead of hlt: a VM's vCPU is not parked by the host
#     release    no KernelDebugBuild/KernelPrinting
# Makes OUT_DIR/sel4.elf and OUT_DIR/sel4_32.elf (QEMU's -kernel). Needs gcc for x86-64, cmake,
# ninja and the network (seL4's source and its Python modules, in OUT_DIR).
# SPDX-License-Identifier: BSD-2-Clause
set -e
OUT=$(mkdir -p "$1" && cd "$1" && pwd); shift
SEL4_COMMIT=6e7c3b733d296cfd88d5fbf635c96e447a882374
PCID=OFF; DOMAINS="-DKernelNumDomains=16 -DKernelNumDomainSchedules=100"; NODES=""; POLL=0
DEBUG="-DKernelDebugBuild=ON -DKernelPrinting=ON -DKernelVerificationBuild=OFF -DHardwareDebugAPI=ON"
for v in "$@"; do case $v in
    pcid) PCID=ON ;;
    smp) DOMAINS="-DKernelNumDomains=1 -DKernelNumDomainSchedules=2"; NODES="-DKernelMaxNumNodes=16" ;;
    idle-poll) POLL=1 ;;
    release) DEBUG="" ;;
    *) echo "unknown variant: $v" >&2; exit 2 ;;
esac; done
if [ ! -d "$OUT/seL4/.git" ]; then
    git init -q "$OUT/seL4"
    git -C "$OUT/seL4" fetch -q --depth 1 https://github.com/seL4/seL4.git $SEL4_COMMIT
    git -C "$OUT/seL4" checkout -q FETCH_HEAD
fi
[ -x "$OUT/venv/bin/python" ] || { python3 -m venv "$OUT/venv"; "$OUT/venv/bin/pip" install -q ply lxml jinja2 pyyaml pyfdt six future; }
git -C "$OUT/seL4" checkout -q src/arch/x86/idle.S
[ $POLL = 0 ] || sed -i 's/^    1: hlt$/    1: pause/' "$OUT/seL4/src/arch/x86/idle.S"
rm -rf "$OUT/build" "$OUT/install"
# shellcheck disable=SC2086
cmake -GNinja -DCMAKE_INSTALL_PREFIX="$OUT/install" -DPYTHON3="$OUT/venv/bin/python" \
    -DKernelIsMCS=ON -DKernelRootCNodeSizeBits=17 -DLibSel4UseThreadLocals=OFF $DOMAINS $NODES \
    -DKernelSel4Arch=x86_64 -DKernelPlatform=pc99 -DKernelX86MicroArch=generic -DKernelIOMMU=ON \
    $DEBUG -DKernelSupportPCID=$PCID -DKernelVTX=OFF -DCROSS_COMPILER_PREFIX=x86_64-linux-gnu- \
    -S "$OUT/seL4" -B "$OUT/build" > "$OUT/cmake.log"
cmake --build "$OUT/build" > "$OUT/build.log"
cmake --install "$OUT/build" > /dev/null
git -C "$OUT/seL4" checkout -q src/arch/x86/idle.S
cp "$OUT/install/bin/kernel.elf" "$OUT/sel4.elf"
x86_64-linux-gnu-objcopy -O elf32-i386 "$OUT/sel4.elf" "$OUT/sel4_32.elf"
echo "$OUT/sel4_32.elf (variants: ${*:-none})"
