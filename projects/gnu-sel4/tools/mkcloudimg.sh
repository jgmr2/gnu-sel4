#!/bin/sh
# Build bootable GRUB2 raw disk (cloud.img) and GCP Compute Engine sparse tarball (gcp-image.tar.gz)
set -e

DISK="$1"
LOADER="$2"
KERNEL32="$3"
OUT_IMG="$4"
OUT_GCP="$5"

gzip -9 -c "$LOADER" > loader.img.gz

cat > grub.cfg << 'EOF'
serial --unit=0 --speed=115200
terminal_input serial
terminal_output serial
set timeout=0
menuentry "GNU/seL4 Cloud" {
    insmod ext2
    insmod multiboot
    multiboot /boot/sel4_32.elf
    module /boot/loader.img.gz
    boot
}
EOF

part1=$(python3 -c 'import sys; m=open(sys.argv[1],"rb").read(512); print(int.from_bytes(m[458:462],"little")//2048)' "$DISK")
dd if="$DISK" of=cloud-part.img bs=1M skip=1 count="$part1" conv=sparse status=none

cat > boot.cmds << EOF
mkdir /boot
mkdir /boot/grub
rm /boot/sel4_32.elf
write $KERNEL32 /boot/sel4_32.elf
sif /boot/sel4_32.elf uid 0
sif /boot/sel4_32.elf gid 0
rm /boot/loader.img.gz
write loader.img.gz /boot/loader.img.gz
sif /boot/loader.img.gz uid 0
sif /boot/loader.img.gz gid 0
rm /boot/grub/grub.cfg
write grub.cfg /boot/grub/grub.cfg
sif /boot/grub/grub.cfg uid 0
sif /boot/grub/grub.cfg gid 0
EOF
debugfs -w -f boot.cmds cloud-part.img >/dev/null

cp "$DISK" "$OUT_IMG"
dd if=cloud-part.img of="$OUT_IMG" bs=1M seek=1 conv=notrunc status=none
rm -f cloud-part.img boot.cmds grub.cfg

grub-mkimage -O i386-pc -d /usr/lib/grub/i386-pc -o core.img \
    -p '(hd0,msdos1)/boot/grub' biosdisk part_msdos ext2 multiboot normal serial terminal configfile gzio

python3 - "$OUT_IMG" /usr/lib/grub/i386-pc/boot.img core.img << 'PYEOF'
import sys
img_path, boot_path, core_path = sys.argv[1:4]
boot = open(boot_path, "rb").read()
core = bytearray(open(core_path, "rb").read())
nsectors = (len(core) + 511) // 512
assert nsectors <= 2047, f"core.img too large: {len(core)} bytes"
core[508:510] = (nsectors - 1).to_bytes(2, "little")
with open(img_path, "r+b") as f:
    f.seek(0)
    f.write(boot[:440])
    f.seek(512)
    f.write(core)
PYEOF
rm -f core.img

# GCP Compute Engine requires disk.raw virtual size to be a multiple of 1 GiB (sparse tar)
cp "$OUT_IMG" disk.raw
truncate -s 1G disk.raw
tar -czSf "$OUT_GCP" disk.raw
rm -f disk.raw

ls -lh "$OUT_IMG" "$OUT_GCP" loader.img.gz
