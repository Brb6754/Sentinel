#!/usr/bin/env bash
# Compila el proyecto en modo Debug o Release.
# Uso: ./scripts/build.sh [Debug|Release]
set -euo pipefail

BUILD_TYPE="${1:-Debug}"
BUILD_DIR="build"

echo "[build] Tipo: ${BUILD_TYPE}"
cmake -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
cmake --build "${BUILD_DIR}" --parallel "$(nproc)"
echo "[build] Binario en ./${BUILD_DIR}/sentinel"
