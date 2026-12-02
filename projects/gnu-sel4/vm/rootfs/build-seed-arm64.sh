#!/bin/sh
set -eu
cd "$(dirname "$0")"
REPO_MAIN="https://dl-cdn.alpinelinux.org/alpine/v3.24/main"
REPO_COMM="https://dl-cdn.alpinelinux.org/alpine/v3.24/community"
SEED=/tmp/seed-arm64
OUT=out-arm64
mkdir -p "$OUT"
rm -rf "$SEED" && mkdir -p "$SEED/etc/apk/keys"
echo "[1/3] Descargando Alpine + Docker aarch64..."
# shellcheck disable=SC2046
apk add --arch aarch64 --allow-untrusted -X "$REPO_MAIN" -X "$REPO_COMM" \
    --root "$SEED" --initdb --no-scripts --no-cache $(cat packages)
echo "[2/3] Creando enlaces busybox y repos..."
if [ -x "$SEED/bin/busybox" ]; then
    busybox --list-full | while read -r app; do
        [ -e "$SEED/$app" ] || ln -s /bin/busybox "$SEED/$app"
    done
fi
printf '%s\n%s\n' "$REPO_MAIN" "$REPO_COMM" > "$SEED/etc/apk/repositories"
sed -i 's/^docker:x:[0-9]*:/docker:x:999:/' "$SEED/etc/group" 2>/dev/null || true
echo "[3/3] Creando $OUT/vm-seed.ext4 (1G sparse)..."
rm -f "$OUT/vm-seed.ext4"
mke2fs -q -t ext4 -L gnu-sel4-vm -d "$SEED" "$OUT/vm-seed.ext4" 1G
ls -lh "$OUT/vm-seed.ext4"
