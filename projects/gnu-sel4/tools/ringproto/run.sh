#!/bin/sh
# Ring prototype (docs/roadmap.md, "Rings"): two Microkit PDs, a client on core 0 and a server on
# core 1, sharing one page; it prints the cost of a request through the ring (both spinning, and
# with adaptive polling: the server spins SPIN after the last request, then sleeps). Independent of
# GNU/seL4: it builds in seconds and boots in QEMU with 2 cores.
#   [MODE=adapt|burst-same|burst-other] tools/ringproto/run.sh [KERNEL_ELF32]
#   (default kernel: the SDK's smp-debug; tools/sel4-kernel.sh makes others)
#   burst-*: K requests queued at once, one wake-up per burst, no dedicated core (burst.c)
# SPDX-License-Identifier: BSD-2-Clause
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../../build-ringproto}
mkdir -p "$OUT"
cp "$HERE"/*.c "$HERE"/*.h "$HERE"/ring.system "$OUT"/
case ${MODE:=adapt} in
    adapt) CLIENT=client.c; FLAGS= ;;
    burst-other) CLIENT=burst.c; FLAGS= ;;
    burst-same) CLIENT=burst.c; FLAGS=-DSAMECORE; sed -i 's/name="server" priority="200" cpu="1"/name="server" priority="200" cpu="0"/' "$OUT/ring.system" ;;
    *) echo "MODE: adapt, burst-same or burst-other" >&2; exit 2 ;;
esac
docker run --rm -i -e CLIENT=$CLIENT -e FLAGS=$FLAGS -v "$OUT":"$OUT" -w "$OUT" gnu-sel4-dev-llvm:local sh -c '
S=/deps/sdk/microkit-sdk-2.3.1; B=$S/board/x86_64_generic/smp-debug
cp $CLIENT client_src.c
for p in client server; do
  src=$p.c; [ $p = client ] && src=client_src.c
  clang --target=x86_64-unknown-elf -ffreestanding -nostdlib -O2 -mno-red-zone -fno-pic $FLAGS -I$B/include -c $src -o $p.o
  ld.lld -L$B/lib $p.o -lmicrokit -Tmicrokit.ld -o $p.elf
done
MICROKIT_SDK=$S /deps/third_party/microkit/target/release/microkit ring.system --search-path . \
  --board x86_64_generic --config smp-debug -o loader.img -r report.txt >/dev/null
cp $B/elf/sel4_32.elf sdk_sel4_32.elf'
KERNEL=${1:-$OUT/sdk_sel4_32.elf}
timeout "${TIMEOUT:-28}" qemu-system-x86_64 -machine q35 -accel kvm -cpu host,+invtsc,+fsgsbase,+pdpe1gb,+xsaveopt \
  -smp 2 -m 1G -kernel "$KERNEL" -initrd "$OUT/loader.img" -display none \
  -serial file:"$OUT/serial.log" -monitor none -nic none || true
tr -d '\r' < "$OUT/serial.log" | grep -E "^(RING|ADAPT|BURST|PPC)" || { echo "no results: see $OUT/serial.log"; exit 1; }
