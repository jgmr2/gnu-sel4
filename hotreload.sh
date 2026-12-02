#!/bin/sh
# ./hotreload.sh <app> [--no-restart]
# Compila un binario de anillo 3 ARM64 (PLATFORM=qemu-arm) y lo reemplaza en caliente
# dentro de GNU/seL4 via SSH (puerto 2223) sin reiniciar QEMU ni el contenedor gnu-sel4-ai.
set -eu
cd "$(dirname "$0")"

APP="${1:-}"
if [ -z "$APP" ]; then
    echo "Uso: $0 <app> [--no-restart]   (ej: wlterm, compositor, wldemo)" >&2
    exit 1
fi
NORESTART="${2:-}"

mkdir -p .cache/ai-ssh
if [ ! -f .cache/ai-ssh/id_ed25519 ]; then
    ssh-keygen -t ed25519 -N "" -f .cache/ai-ssh/id_ed25519 >/dev/null
fi
KEY=".cache/ai-ssh/id_ed25519"
SSH_OPTS="-o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5 -i $KEY -p 2223"

echo "[1/3] Compilando $APP para ARM64 (PLATFORM=qemu-arm)..."
docker compose run --rm --no-deps --user root -e PLATFORM=qemu-arm -e BUILD_DIR=/work/projects/gnu-sel4/build-qemu-arm shell \
    make PLATFORM=qemu-arm only "T=bin/$APP"

BIN="projects/gnu-sel4/build-qemu-arm/bin/$APP"
if [ ! -f "$BIN" ]; then
    echo "No se encontró el binario compilado: $BIN" >&2
    exit 1
fi

echo "[2/3] Subiendo $APP a GNU/seL4 (127.0.0.1:2223)..."
ssh $SSH_OPTS user@127.0.0.1 "cat > /tmp/${APP}.new && sudo mv /tmp/${APP}.new /bin/${APP} && sudo chmod 755 /bin/${APP}" < "$BIN"

if [ "$NORESTART" != "--no-restart" ]; then
    case "$APP" in
        compositor|wlterm)
            echo "[3/3] Reiniciando compositor en caliente (anillo 3)..."
            ssh $SSH_OPTS user@127.0.0.1 "pkill -TERM -x compositor || true"
            ;;
        *)
            echo "[3/3] Binario /bin/$APP actualizado en caliente."
            ;;
    esac
fi
echo "Hot-reload completado: /bin/$APP"
