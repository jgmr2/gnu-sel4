#!/bin/sh
# wasmkit/make-rootfs.sh <out.img> [size-MiB]: the browser port's RAM disk (TODO item 24): an ext2
# of its own (the layout fs_ext2 reads: 4 KiB blocks, no dir_index or resize_inode) with the
# directories, /etc from rootfs/, and the accounts of rootfs/ plus the desktop's (x /
# holamundo, desktop/accounts). The programs are added by build.sh. Nothing of a real disk is
# copied, so nothing of anybody's is published. Needs mke2fs and debugfs (e2fsprogs).
#
# SPDX-License-Identifier: BSD-2-Clause
set -eu
OUT=$1; MB=${2:-64}
HERE=$(cd "$(dirname "$0")" && pwd)
POSIX=$(dirname "$HERE")
ROOTFS=$POSIX/rootfs
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

# The accounts: rootfs/'s plus the desktop's, merged as at an install (tools/merge_accounts.py)
for f in passwd group shadow; do
    if [ -f "$POSIX/desktop/accounts/$f" ]; then
        python3 "$POSIX/tools/merge_accounts.py" "$f" "$ROOTFS/etc/$f" "$POSIX/desktop/accounts/$f" "$T/$f" || true
    fi
    [ -f "$T/$f" ] || cp "$ROOTFS/etc/$f" "$T/$f"
done

rm -f "$OUT"
truncate -s "${MB}M" "$OUT"
mke2fs -q -F -t ext2 -b 4096 -I 256 -L gnu-sel4 -O ^dir_index,^resize_inode "$OUT"

{
    for d in bin sbin etc home home/x home/user root tmp run dev proc mnt var var/log usr usr/bin usr/share \
             usr/share/terminfo usr/share/terminfo/x usr/share/terminfo/v usr/share/terminfo/l usr/share/terminfo/d \
             usr/share/vim; do
        echo "mkdir /$d"; echo "sif /$d uid 0"; echo "sif /$d gid 0"; echo "sif /$d mode 040755"
    done
    echo "sif /tmp mode 041777"; echo "sif /root mode 040700"
    echo "sif /home/x uid 1002";  echo "sif /home/x gid 1002";  echo "sif /home/x mode 040700"
    echo "sif /home/user uid 1000"; echo "sif /home/user gid 1000"; echo "sif /home/user mode 040700"
    for f in hostname hosts motd os-release profile shells resolv.conf group; do
        [ -f "$ROOTFS/etc/$f" ] || continue
        src=$ROOTFS/etc/$f; [ "$f" = group ] && src=$T/group
        echo "write $src /etc/$f"; echo "sif /etc/$f mode 0100644"; echo "sif /etc/$f uid 0"; echo "sif /etc/$f gid 0"
    done
    echo "write $T/passwd /etc/passwd"; echo "sif /etc/passwd mode 0100644"; echo "sif /etc/passwd uid 0"; echo "sif /etc/passwd gid 0"
    echo "write $T/shadow /etc/shadow"; echo "sif /etc/shadow mode 0100600"; echo "sif /etc/shadow uid 0"; echo "sif /etc/shadow gid 0"
    echo "symlink /etc/mtab /proc/mounts"
} > "$T/cmds"
debugfs -w -f "$T/cmds" "$OUT" > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
echo "rootfs: $OUT (${MB} MiB ext2)"
