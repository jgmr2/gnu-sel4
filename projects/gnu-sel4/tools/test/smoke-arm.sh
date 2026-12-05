#!/bin/sh
# tools/test/smoke-arm.sh [disk.img]: the ARM64 build's quick check after a change, one command:
# boots (no service failure), logs in (a fresh user password), runs the core test programs
# (files, processes, job control, terminals, asynchronous signals, loopback sockets), gzip both
# ways, a DHCP lease from QEMU, /proc/log
# has the signal's event, powers off by PSCI. JSON lines, then one summary
# line {"test":"smoke-arm","ok":...}. Needs `make PLATFORM=qemu-arm image`; the disk is copied
# (default: build-qemu-arm/test-disk.img, from tools/test/test-disk.sh).
# SPDX-License-Identifier: BSD-2-Clause
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
DISK=${1:-$HERE/../../build-qemu-arm/test-disk.img}
P=Smoke-123
TEST=smoke-arm TIMEOUT=${TIMEOUT:-60} exec "$HERE/arm.sh" "$DISK" \
    'expect:login: ' 'absent:s6-rc failed' 'absent:segmentation fault' \
    'send:user' 'expect:New password: ' "send:$P" 'expect:Retype new password: ' "send:$P" 'expect:user@gnu-sel4' \
    'send:r=0; for t in filetest proctest jobtest ptytest asynctest phase1test fbtest wltest "nettest local"; do command -v ${t%% *} >/dev/null || continue; $t >/tmp/t.log 2>&1 || { r=1; echo FAILED $t; grep -E "FAIL" /tmp/t.log | head -5; }; done; [ "$(echo gz-ok | gzip | gzip -d)" = gz-ok ] || { r=1; echo FAILED gzip; }; grep -q "\"ev\":\"async-signal\"" /proc/log || { r=1; echo FAILED log; }; i=0; until grep -q 10.0.2. /proc/net/dhcp; do i=$((i+1)); [ $i -gt 10 ] && { r=1; echo FAILED dhcp; break; }; sleep 1; done; [ $r = 0 ] || grep -E "page-denied|fault" /proc/log | tail -4; echo SMOKE=$r' \
    'expect:SMOKE=0' \
    "send:echo $P | sudo -S poweroff" 'expect:powering off' 'exit'
