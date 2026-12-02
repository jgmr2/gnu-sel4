#!/bin/sh
# Builds the ARM64 VM's boot image (out-arm64/vmlinuz = uncompressed ARM64 Image,
# out-arm64/initramfs.cpio.gz, out-arm64/vm-seed.ext4) from Alpine 3.24 aarch64 packages.
# SPDX-License-Identifier: BSD-2-Clause
set -eu
cd "$(dirname "$0")"

REPO_MAIN="https://dl-cdn.alpinelinux.org/alpine/v3.24/main"
REPO_COMM="https://dl-cdn.alpinelinux.org/alpine/v3.24/community"
ROOT=/tmp/rootfs-arm64
TMP=/tmp/pkgs-arm64
OUT=out-arm64

rm -rf "$ROOT" "$TMP" && mkdir -p "$ROOT" "$TMP/etc/apk" "$OUT"
# Fetch keys first with --allow-untrusted so subsequent apk calls verify or work cleanly
apk add --arch aarch64 --allow-untrusted -X "$REPO_MAIN" -X "$REPO_COMM" \
    --root "$TMP" --initdb --no-scripts --no-cache \
    alpine-keys linux-virt busybox-static apk-tools-static e2fsprogs-static ca-certificates-bundle musl-dev linux-headers >/dev/null

# Skeleton
cd "$ROOT"
mkdir -p bin sbin usr/bin usr/sbin etc/ssl/certs etc/apk/keys lib/modules dev proc sys run tmp root var/log
chmod 1777 tmp; chmod 700 root
cd - >/dev/null

cp "$TMP/bin/busybox.static" "$ROOT/bin/busybox"
# Host busybox in alpine:3.24 lists all busybox applets identically
busybox --list-full | while read -r app; do
    [ -e "$ROOT/$app" ] || ln -s /bin/busybox "$ROOT/$app"
done

cp "$TMP/sbin/apk.static" "$ROOT/sbin/"
cp "$TMP"/etc/apk/keys/*.pub "$ROOT/etc/apk/keys/" 2>/dev/null || cp "$TMP"/usr/share/apk/keys/aarch64/*.pub "$ROOT/etc/apk/keys/" 2>/dev/null || true
cp "$TMP/etc/ssl/certs/ca-certificates.crt" "$ROOT/etc/ssl/certs/"
ln -sf certs/ca-certificates.crt "$ROOT/etc/ssl/cert.pem"
echo "v$(cut -d. -f1,2 /etc/alpine-release)" > "$ROOT/etc/alpine-branch"
cat packages > "$ROOT/etc/vm-packages"

# Static e2fsprogs from e2fsprogs-static
for b in mke2fs e2fsck resize2fs; do
    if [ -f "$TMP/sbin/$b.static" ]; then
        cp "$TMP/sbin/$b.static" "$ROOT/sbin/$b"
    elif [ -f "$TMP/sbin/$b" ]; then
        cp "$TMP/sbin/$b" "$ROOT/sbin/$b"
    elif [ -f "$TMP/usr/sbin/$b.static" ]; then
        cp "$TMP/usr/sbin/$b.static" "$ROOT/usr/sbin/$b"
    elif [ -f "$TMP/usr/sbin/$b" ]; then
        cp "$TMP/usr/sbin/$b" "$ROOT/usr/sbin/$b"
    fi
done
ln -sf mke2fs "$ROOT/sbin/mkfs.ext4"

# Kernel Image (libvmm aarch64 expects uncompressed Image; extract EFI zboot gzip payload if needed)
if head -c 8 "$TMP/boot/vmlinuz-virt" | grep -q "zimg"; then
    python3 -c '
import gzip, struct, sys
d = open(sys.argv[1], "rb").read()
off, sz = struct.unpack_from("<II", d, 8)
open(sys.argv[2], "wb").write(gzip.decompress(d[off:off+sz]))
' "$TMP/boot/vmlinuz-virt" "$OUT/vmlinuz"
elif gzip -t "$TMP/boot/vmlinuz-virt" 2>/dev/null; then
    gzip -dc "$TMP/boot/vmlinuz-virt" > "$OUT/vmlinuz"
else
    cp "$TMP/boot/vmlinuz-virt" "$OUT/vmlinuz"
fi

KVER=$(ls "$TMP/lib/modules")
cp -a "$TMP/lib/modules/$KVER" "$ROOT/lib/modules/"
for d in drivers/gpu drivers/media drivers/usb drivers/hid drivers/input drivers/infiniband \
         drivers/net/wireless drivers/bluetooth drivers/isdn sound net/bluetooth net/wireless \
         drivers/net/ethernet drivers/net/wan drivers/net/wwan drivers/net/can drivers/net/hamradio \
         drivers/md drivers/scsi drivers/ata drivers/nvme drivers/target drivers/mtd drivers/iio \
         drivers/crypto drivers/net/phy drivers/net/pcs drivers/net/mdio drivers/net/usb \
         net/sunrpc net/ceph net/rds net/tipc net/sctp net/mac80211 net/rxrpc \
         fs/xfs fs/btrfs fs/ocfs2 fs/nfs fs/nfsd fs/smb fs/f2fs fs/ceph fs/gfs2 fs/ntfs3 fs/jfs \
         fs/dlm fs/nilfs2 fs/ubifs fs/bcachefs fs/reiserfs fs/hfs fs/hfsplus fs/udf fs/orangefs \
         fs/afs fs/coda fs/lockd fs/nfs_common fs/minix fs/ufs fs/affs fs/befs fs/omfs fs/efs; do
    rm -rf "$ROOT/lib/modules/$KVER/kernel/$d"
done
find "$ROOT/lib/modules" -name "*.ko.gz" -exec gunzip {} +
depmod -b "$ROOT" "$KVER" 2>/dev/null || true

# Overlay + prebuilt aarch64 sel4-agent (placed in out-arm64/sel4-agent before calling this script or built by host)
mkdir -p "$ROOT/ours/sbin"
cp -a overlay/. "$ROOT/ours/"
mv "$ROOT/ours/init" "$ROOT/init"
if [ -f "$OUT/sel4-agent" ]; then
    cp "$OUT/sel4-agent" "$ROOT/ours/sbin/sel4-agent"
    chmod 755 "$ROOT/ours/sbin/sel4-agent"
fi
mkdir -p "$ROOT/usr/share/udhcpc"
cp overlay/usr/share/udhcpc/default.script "$ROOT/usr/share/udhcpc/"

(cd "$ROOT" && find . | LC_ALL=C sort | cpio -o -H newc --quiet) | gzip -n -6 > "$OUT/initramfs.cpio.gz"
echo "ARM64 VM kernel $KVER -> $OUT/vmlinuz ($(du -sh "$OUT/vmlinuz" | cut -f1)), initramfs ($(du -sh "$OUT/initramfs.cpio.gz" | cut -f1))"
