#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="${OUT_DIR:-${SCRIPT_DIR}/out}"

echo "================================================================="
echo " Building Clarion QY8 Bootloader (qy8-loader)"
echo " Output directory: ${OUT_DIR}"
echo "================================================================="

mkdir -p "${OUT_DIR}"

docker run --rm \
    -v "${SCRIPT_DIR}:/src:ro" \
    -v "${OUT_DIR}:/out" \
    debian:bookworm-slim \
    bash -c '
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc-arm-none-eabi binutils-arm-none-eabi >/dev/null

cd /out
echo "[CC] Compiling entry.S..."
arm-none-eabi-gcc -mcpu=cortex-a9 -marm -ffreestanding -nostdlib -fno-builtin \
    -mno-unaligned-access -mfloat-abi=soft -O2 -c /src/entry.S -o entry.o

echo "[CC] Compiling main.c..."
arm-none-eabi-gcc -mcpu=cortex-a9 -marm -ffreestanding -nostdlib -fno-builtin \
    -mno-unaligned-access -mfloat-abi=soft -O2 -c /src/main.c -o main.o

echo "[LD] Linking qy8-boot.elf..."
arm-none-eabi-ld -T /src/linker.ld entry.o main.o -o qy8-boot.elf

echo "[OBJCOPY] Generating qy8-boot.bin..."
arm-none-eabi-objcopy -O binary qy8-boot.elf qy8-boot.bin

echo "[OBJDUMP] Generating qy8-boot.dis..."
arm-none-eabi-objdump -d qy8-boot.elf > qy8-boot.dis

rm -f entry.o main.o
'

echo "✓ Clarion QY8 bootloader build complete: ${OUT_DIR}/qy8-boot.bin"
