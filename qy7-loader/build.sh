#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

# ==============================================================================
# Build Script for Clarion QY7 Bootloader (qy7-loader)
# ==============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="${WORK_DIR:-${SCRIPT_DIR}/../out/work}"
OUT_DIR="${OUT_DIR:-${SCRIPT_DIR}/out}"
CACHE_DIR="${CACHE_DIR:-${WORK_DIR}/cache}"
TOOLCHAIN_DIR="${WORK_DIR}/toolchain/sh4-linux"

echo "================================================================="
echo " Building Clarion QY7 Bootloader (qy7-loader)"
echo " Host: $(uname -s) $(uname -m)"
echo " Output directory: ${OUT_DIR}"
echo "================================================================="

mkdir -p "${CACHE_DIR}" "${WORK_DIR}/toolchain" "${OUT_DIR}"

# 1. Select and download cross-toolchain matching host architecture
HOST_ARCH="$(uname -m)"
case "${HOST_ARCH}" in
    x86_64|amd64) ARCH="x86_64" ;;
    aarch64|arm64) ARCH="arm64" ;;
    *) echo "ERROR: Unsupported host architecture: ${HOST_ARCH}"; exit 1 ;;
esac

TAR_NAME="${ARCH}-gcc-13.2.0-nolibc-sh4-linux.tar.xz"
TAR_URL="https://cdn.kernel.org/pub/tools/crosstool/files/bin/${ARCH}/13.2.0/${TAR_NAME}"

if [ ! -d "${TOOLCHAIN_DIR}/bin" ]; then
    if [ ! -f "${CACHE_DIR}/${TAR_NAME}" ]; then
        echo "[FETCH] Downloading SH-4 cross-compiler from cdn.kernel.org..."
        curl -L --fail --progress-bar -o "${CACHE_DIR}/${TAR_NAME}.tmp" "${TAR_URL}"
        mv "${CACHE_DIR}/${TAR_NAME}.tmp" "${CACHE_DIR}/${TAR_NAME}"
    fi
    echo "[EXTRACT] Extracting toolchain..."
    tar -xf "${CACHE_DIR}/${TAR_NAME}" -C "${WORK_DIR}/toolchain"
    # The tarball unpacks into gcc-13.2.0-nolibc/sh4-linux/
    if [ -d "${WORK_DIR}/toolchain/gcc-13.2.0-nolibc/sh4-linux" ] && [ ! -d "${TOOLCHAIN_DIR}" ]; then
        ln -sf "${WORK_DIR}/toolchain/gcc-13.2.0-nolibc/sh4-linux" "${TOOLCHAIN_DIR}"
    fi
fi

# 2. Build in Docker (using debian:bookworm-slim)
echo "[DOCKER] Compiling qy7-loader in container..."
docker run --rm \
    -e QY7_ESCR02_FIX \
    -v "${SCRIPT_DIR}:/src:ro" \
    -v "${TOOLCHAIN_DIR}:/tc:ro" \
    -v "${OUT_DIR}:/out" \
    debian:bookworm-slim \
    bash -c '
set -euo pipefail
export PATH="/tc/bin:$PATH"
QY7_CFLAGS=()
if [ "${QY7_ESCR02_FIX:-0}" = "1" ]; then
    QY7_CFLAGS+=(-DQY7_ESCR02_FIX=1)
fi

cd /out
echo "[CC] Compiling entry.S..."
sh4-linux-gcc -c -m4a-nofpu /src/entry.S -o entry.o

echo "[CC] Compiling main.c..."
sh4-linux-gcc -c -m4a-nofpu -O2 -Wall -Wextra -ffreestanding -fno-builtin -fno-stack-protector "${QY7_CFLAGS[@]}" /src/main.c -o main.o

echo "[LD] Linking qy7-boot.elf..."
sh4-linux-ld -T /src/linker.ld -nostdlib entry.o main.o -o qy7-boot.elf

echo "[OBJCOPY] Generating qy7-boot.bin..."
sh4-linux-objcopy -O binary qy7-boot.elf qy7-boot.bin

echo "[OBJDUMP] Generating qy7-boot.dis..."
sh4-linux-objdump -d qy7-boot.elf > qy7-boot.dis

rm -f entry.o main.o
'

echo "✓ Clarion QY7 bootloader build complete: ${OUT_DIR}/qy7-boot.bin"
