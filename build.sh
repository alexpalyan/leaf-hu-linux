#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

# ==============================================================================
# Autonomous Dual-Slot Linux SD Card Build Script
# ==============================================================================
# Builds Linux 6.6 LTS and stage-1 bootloaders for Clarion QY7 and QY8 units,
# formats a standalone FAT32 partition (HULINUX), and generates a unified
# bootable SD card image entirely from scratch.
#
# Requirements: bash, Docker, Python 3.
# ==============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export OUT_DIR="${OUT_DIR:-${SCRIPT_DIR}/out}"
export WORK_DIR="${WORK_DIR:-${OUT_DIR}/work}"
export CACHE_DIR="${CACHE_DIR:-${OUT_DIR}/cache}"

CARD_OUT="${OUT_DIR}/linux-card.img"
FAT_IMG="${WORK_DIR}/fat32_hulinux.img"
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "${SCRIPT_DIR}" log -1 --format=%ct -- kernel/files)}"
export SOURCE_DATE_EPOCH

QY7_LOADER_OUT="${OUT_DIR}/qy7-loader"
QY7_KERNEL_OUT="${OUT_DIR}/qy7-kernel"
QY8_LOADER_OUT="${OUT_DIR}/qy8-loader"
QY8_KERNEL_OUT="${OUT_DIR}/qy8-kernel"

echo "================================================================="
echo " Building Clarion Dual-Slot Linux SD Card (from scratch)"
echo " Host: $(uname -s) $(uname -m)"
echo " Working directory: ${WORK_DIR}"
echo " Destination image: ${CARD_OUT}"
echo "================================================================="

mkdir -p "${OUT_DIR}" "${WORK_DIR}" "${CACHE_DIR}"

# 1. Build Clarion QY7 bootloader
echo ""
echo "[1/4] Building Clarion QY7 bootloader (qy7-loader)..."
OUT_DIR="${QY7_LOADER_OUT}" "${SCRIPT_DIR}/qy7-loader/build.sh"

# 2. Build Clarion QY8 bootloader
echo ""
echo "[2/4] Building Clarion QY8 bootloader (qy8-loader)..."
OUT_DIR="${QY8_LOADER_OUT}" "${SCRIPT_DIR}/qy8-loader/build.sh"

# 3. Build Unified Linux kernels (QY7 arch/sh + QY8 arch/arm)
echo ""
echo "[3/4] Building Clarion Unified Linux Kernels (arch/sh & arch/arm)..."
OUT_DIR="${OUT_DIR}" "${SCRIPT_DIR}/kernel/build.sh" all

# Build static QY8 PPP tools before populating HULINUX.
PPP_ARCHIVE="${CACHE_DIR}/ppp-2.5.2.tar.gz"
PPP_SHA256=d7457f0ff409cb2d7a0d8382ef6302520d664895ac5568cb3dce727d71a2a1f5
if [ ! -f "${PPP_ARCHIVE}" ]; then
    curl -fL https://github.com/ppp-project/ppp/archive/v2.5.2.tar.gz -o "${PPP_ARCHIVE}.tmp"
    echo "${PPP_SHA256}  ${PPP_ARCHIVE}.tmp" | shasum -a 256 -c -
    mv "${PPP_ARCHIVE}.tmp" "${PPP_ARCHIVE}"
fi
echo "${PPP_SHA256}  ${PPP_ARCHIVE}" | shasum -a 256 -c -

docker run --rm -v "${PPP_ARCHIVE}:/ppp.tar.gz:ro" -v "${WORK_DIR}:/work" \
    -e SOURCE_DATE_EPOCH debian:bookworm-slim bash -c '
    set -euo pipefail
    export DEBIAN_FRONTEND=noninteractive
    dpkg --add-architecture armhf
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends gcc gcc-arm-linux-gnueabihf \
        libc6-dev-armhf-cross libcrypt-dev:armhf make autoconf automake \
        autoconf-archive libtool pkg-config
    cd /tmp
    tar -xzf /ppp.tar.gz
    cd ppp-2.5.2
    ./autogen.sh
    CC=arm-linux-gnueabihf-gcc LDFLAGS=-static ./configure \
        --build="$(gcc -dumpmachine)" --host=arm-linux-gnueabihf \
        --disable-shared --enable-static --disable-plugins --without-openssl \
        --disable-eaptls --disable-peap
    make -C pppd LDFLAGS="-static" pppd_LDFLAGS="-all-static" pppd
    make -C chat LDFLAGS="-all-static" chat
    for tool in pppd chat; do
        arm-linux-gnueabihf-strip -o "/work/$tool" "$tool/$tool"
        if arm-linux-gnueabihf-readelf -l "/work/$tool" | grep -q INTERP; then
            echo "$tool requires a dynamic loader" >&2
            exit 1
        fi
    done
'

# 4. Format standalone FAT32 volume (HULINUX, 256 MiB)
echo ""
echo "[4/4] Formatting standalone FAT32 volume 'HULINUX' (256 MiB)..."
cat << 'EOF2' > "${WORK_DIR}/README.txt"
Clarion Linux Open Boot Card (Volume: HULINUX)
==============================================
Autonomous Linux kernel v6.6 LTS and bare-metal loaders for Nissan Leaf:
- Clarion QY7 (Leaf ZE0/AZE0 2011-2017, Renesas SH-4A)
- Clarion QY8 / QY8652NB (Leaf ZE1 2018+, Renesas R-Car M1A / R8A7778)

Stateless RAM-only execution:
No changes are ever written to onboard vehicle NOR/NAND flash.
EOF2

docker run --rm -v "${WORK_DIR}:/work" debian:sid-slim bash -c '
    set -euo pipefail
    export DEBIAN_FRONTEND=noninteractive
    export TZ=UTC
    SOURCE_DATE_EPOCH="'"${SOURCE_DATE_EPOCH}"'"
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends dosfstools mtools >/dev/null
    truncate -s 256M /work/fat32_hulinux.img
    touch -d "@${SOURCE_DATE_EPOCH}" /work/README.txt /work/pppd /work/chat
    mkfs.vfat -F 32 -n "HULINUX" -i 434C4152 --invariant /work/fat32_hulinux.img
    mcopy -m -i /work/fat32_hulinux.img /work/README.txt ::README.txt
    mmd -i /work/fat32_hulinux.img ::/bin
    mcopy -m -i /work/fat32_hulinux.img /work/pppd /work/chat ::/bin/
'

# 5. Assemble unified SD card image
echo ""
echo "[ASSEMBLE] Assembling unified dual-slot SD card image..."
python3 "${SCRIPT_DIR}/card/make_dual_card.py" \
    --out "${CARD_OUT}" \
    --qy7-boot "${QY7_LOADER_OUT}/qy7-boot.bin" \
    --qy7-kernel "${QY7_KERNEL_OUT}/zImage" \
    --qy8-boot "${QY8_LOADER_OUT}/qy8-boot.bin" \
    --qy8-kernel "${QY8_KERNEL_OUT}/zImage-dtb" \
    --fat-img "${FAT_IMG}"

CARD_BYTES=$(wc -c < "${CARD_OUT}" | tr -d ' ')
CARD_MB=$(( CARD_BYTES / 1024 / 1024 ))

if command -v sha256sum >/dev/null 2>&1; then
    CARD_SHA=$(sha256sum "${CARD_OUT}" | awk '{print $1}')
else
    CARD_SHA=$(shasum -a 256 "${CARD_OUT}" | awk '{print $1}')
fi

echo ""
echo "================================================================="
echo " Build Completed Successfully!"
echo " Output image: ${CARD_OUT}"
echo " Size: ${CARD_BYTES} bytes (${CARD_MB} MiB)"
echo " SHA256: ${CARD_SHA}"
echo "================================================================="

# Optional macOS verification
if [ "$(uname -s)" = "Darwin" ]; then
    echo ""
    echo "[MACOS VERIFICATION] Verifying raw image mountability with hdiutil..."
    MOUNT_OUT=$(hdiutil attach -readonly -imagekey diskimage-class=CRawDiskImage "${CARD_OUT}" 2>&1 || true)
    echo "${MOUNT_OUT}"
    DISK_NODE=$(echo "${MOUNT_OUT}" | grep -o '/dev/disk[0-9]*' | head -n 1 || true)
    if [ -d "/Volumes/HULINUX" ]; then
        echo "✓ Volume HULINUX successfully mounted at /Volumes/HULINUX:"
        ls -la /Volumes/HULINUX
        cat /Volumes/HULINUX/README.txt
        if [ -n "${DISK_NODE}" ]; then
            hdiutil detach "${DISK_NODE}"
            echo "✓ Volume detached successfully."
        fi
    fi
fi
