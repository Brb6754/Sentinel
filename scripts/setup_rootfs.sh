#!/usr/bin/env bash
# Descarga y descomprime un rootfs Debian mínimo para pruebas.
# Uso: sudo ./scripts/setup_rootfs.sh [destino]
set -euo pipefail

DEST="${1:-/srv/rootfs/debian}"
ARCH="amd64"
SUITE="bookworm"

if [[ $EUID -ne 0 ]]; then
    echo "Este script requiere root (usa sudo)." >&2
    exit 1
fi

command -v debootstrap &>/dev/null || {
    echo "Instalando debootstrap..."
    apt-get install -y debootstrap
}

echo "[setup] Creando rootfs Debian ${SUITE} en ${DEST} …"
mkdir -p "${DEST}"
debootstrap --arch="${ARCH}" "${SUITE}" "${DEST}" http://deb.debian.org/debian

echo "[setup] Rootfs listo en ${DEST}"
echo "[setup] Prueba con: sudo ./build/sentinel run ${DEST} /bin/bash"
