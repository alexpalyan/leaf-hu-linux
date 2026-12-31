#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

# ==============================================================================
# Unified Linux Kernel v6.6 LTS Build Script for Clarion Head Units
# Targets: qy7 (arch/sh, SH-4A) | qy8 (arch/arm, ARMv7 Cortex-A9) | all
# ==============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOP_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
WORK_DIR="${WORK_DIR:-${TOP_DIR}/out/work/kernel}"
OUT_DIR="${OUT_DIR:-${TOP_DIR}/out}"
CACHE_DIR="${CACHE_DIR:-${TOP_DIR}/out/cache}"

TARGET="${1:-all}"
if [ "${TARGET}" != "qy7" ] && [ "${TARGET}" != "qy8" ] && [ "${TARGET}" != "all" ]; then
    echo "Usage: $0 [qy7|qy8|all]"
    exit 1
fi

KERNEL_VER="6.6.160"
KERNEL_TAR="linux-${KERNEL_VER}.tar.xz"
KERNEL_URL="https://cdn.kernel.org/pub/linux/kernel/v6.x/${KERNEL_TAR}"
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "${TOP_DIR}" log -1 --format=%ct -- kernel/files)}"
KBUILD_BUILD_TIMESTAMP="${KBUILD_BUILD_TIMESTAMP:-$(TZ=UTC git -C "${TOP_DIR}" log -1 --format=%cd --date=format-local:'%a %b %d %H:%M:%S %Y' -- kernel/files)}"

echo "================================================================="
echo " Building Clarion Unified Linux Kernel (Target: ${TARGET})"
echo " Kernel: ${KERNEL_VER} LTS"
echo " Host: $(uname -s) $(uname -m)"
echo " Output directory: ${OUT_DIR}"
echo "================================================================="

mkdir -p "${CACHE_DIR}" "${WORK_DIR}" "${OUT_DIR}/qy7-kernel" "${OUT_DIR}/qy8-kernel"

# 1. Fetch kernel tarball into cache
if [ ! -f "${CACHE_DIR}/${KERNEL_TAR}" ]; then
    echo "[FETCH] Downloading ${KERNEL_TAR} from kernel.org..."
    curl -L --fail --progress-bar -o "${CACHE_DIR}/${KERNEL_TAR}.tmp" "${KERNEL_URL}"
    mv "${CACHE_DIR}/${KERNEL_TAR}.tmp" "${CACHE_DIR}/${KERNEL_TAR}"
    echo "[FETCH] Cached: ${CACHE_DIR}/${KERNEL_TAR}"
else
    echo "[FETCH] Using cached kernel archive: ${CACHE_DIR}/${KERNEL_TAR}"
fi

# 2. Build both targets in a unified bookworm container. QY8 uses its GCC 12.2
# cross compiler; sid/ports packages are enabled only for the SH-4 toolchain.
echo "[DOCKER] Launching unified build environment in debian:bookworm-slim..."

docker run --rm \
    -v "${SCRIPT_DIR}:/src:ro" \
    -v "${WORK_DIR}:/work" \
    -v "${CACHE_DIR}:/cache:ro" \
    -v "${OUT_DIR}:/out" \
    debian:bookworm-slim \
    bash -c '
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
KERNEL_VER="'"${KERNEL_VER}"'"
KERNEL_TAR="'"${KERNEL_TAR}"'"
TARGET="'"${TARGET}"'"
SOURCE_DATE_EPOCH="'"${SOURCE_DATE_EPOCH}"'"
KBUILD_BUILD_TIMESTAMP="'"${KBUILD_BUILD_TIMESTAMP}"'"
export SOURCE_DATE_EPOCH KBUILD_BUILD_TIMESTAMP
export KBUILD_BUILD_USER=clarion
export KBUILD_BUILD_HOST=linux-card

echo "[CONTAINER] 1. Installing cross-compilation toolchains..."
dpkg --add-architecture armhf
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
    gcc \
    gcc-arm-linux-gnueabihf \
    libc6-dev-armhf-cross \
    device-tree-compiler \
    bison \
    flex \
    bc \
    libssl-dev \
    libelf-dev \
    kmod \
    cpio \
    xz-utils \
    make \
    python3 \
    ca-certificates \
    file \
    patch \
    debian-ports-archive-keyring > /dev/null


# Function to verify that all config fragment lines are preserved in .config
verify_config() {
    local fragment="$1"
    local config="$2"
    local override_fragment="${3:-}"
    echo "[CONTAINER] Verifying config fragment merge: $(basename "${fragment}")..."
    local failed=0
    while IFS= read -r line || [ -n "$line" ]; do
        # Strip trailing carriage return and whitespace
        line=$(echo "$line" | sed -e "s/^[[:space:]]*//" -e "s/[[:space:]]*$//")
        # Skip empty lines and non-assignment comments
        [ -z "$line" ] && continue
        if [[ "$line" =~ ^#.*is\ not\ set ]]; then
            # Check comment setting: "# CONFIG_FOO is not set"
            local var=$(echo "$line" | awk "{print \$2}")
            if [ -n "${override_fragment}" ] && \
               grep -qE "^(CONFIG_${var#CONFIG_}=|# ${var} is not set$)" "${override_fragment}"; then
                continue
            fi
            if grep -q "^${var}=" "${config}"; then
                echo "ERROR: Config mismatch: expected ${line}, but found $(grep "^${var}=" "${config}")"
                failed=1
            fi
        elif [[ "$line" =~ ^CONFIG_ ]]; then
            local var=$(echo "$line" | cut -d= -f1)
            local val=$(echo "$line" | cut -d= -f2-)
            if ! grep -q "^${var}=${val}$" "${config}"; then
                echo "ERROR: Config mismatch for ${var}: expected \"${val}\", but found in .config:"
                grep "^${var}" "${config}" || echo "  (not present in .config)"
                failed=1
            fi
        fi
    done < "${fragment}"
    if [ "$failed" -ne 0 ]; then
        echo "ERROR: Configuration validation failed for $(basename "${fragment}")!"
        exit 1
    fi
}

# Install SH-4 cross packages only after QY8 has built with bookworm GCC 12.2;
# SH toolchain packages from sid upgrade the generic ARM cross compiler alternatives.
install_qy7_toolchain() {
    echo "[CONTAINER] Enabling sid cross-toolchain packages for QY7 only..."
    echo "deb http://deb.debian.org/debian sid main" > /etc/apt/sources.list.d/sid.list
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends -t sid \
        gcc-sh4-linux-gnu \
        libc6-dev-sh4-cross \
        binutils-sh4-linux-gnu > /dev/null
    echo "deb [signed-by=/usr/share/keyrings/debian-ports-archive-keyring.gpg] http://ftp.ports.debian.org/debian-ports sid main" > /etc/apt/sources.list.d/ports.list
    dpkg --add-architecture sh4
    apt-get update -qq
}

# Function to build QY7
build_qy7() {
    echo "================================================================="
    echo " [CONTAINER] Building Clarion QY7 (SH-4A)"
    echo "================================================================="
    local BUILD_DIR="/tmp/qy7_build"
    local INITRAMFS_ROOT="/tmp/qy7_initramfs"
    rm -rf "${BUILD_DIR}" "${INITRAMFS_ROOT}"
    mkdir -p "${INITRAMFS_ROOT}"/{bin,sbin,dev,proc,sys,tmp,etc,root}

    # Fetch BusyBox for SH-4
    cd /tmp
    apt-get download busybox-static:sh4 > /dev/null 2>&1
    mkdir -p /tmp/bb_unpack_sh4
    dpkg-deb -x busybox-static*sh4*.deb /tmp/bb_unpack_sh4

    BUSYBOX_BIN="$(find /tmp/bb_unpack_sh4 -type f -name busybox -print -quit)"
    cp "${BUSYBOX_BIN}" "${INITRAMFS_ROOT}/bin/busybox"
    chmod 755 "${INITRAMFS_ROOT}/bin/busybox"
    for app in [ [[ ash awk basename cat chmod chown clear cp cut date dd df devmem dmesg \
               echo env expr false find free grep head hexdump hostname id kill ln \
               ls md5sum mkdir mknod mktemp mount mv od pidof ping printenv printf ps \
               pwd readlink reboot rm rmdir sed sh sha256sum sleep sort stat sync \
               stty tail tar test timeout touch tr true umount uname uniq uptime vi wc which whoami; do
        ln -sf busybox "${INITRAMFS_ROOT}/bin/${app}"
    done

    echo "[CONTAINER] Installing SCIF3 panel helper..."
    install -m 755 /src/initramfs/panel-init "${INITRAMFS_ROOT}/bin/panel-init"
    sh4-linux-gnu-gcc -O2 -static -Wall /src/initramfs/panelctl.c -o "${INITRAMFS_ROOT}/bin/panelctl"

    echo "[CONTAINER] Compiling QY7 /init..."
    sh4-linux-gnu-gcc -O2 -static -Wall \
        /src/initramfs/init.c -o "${INITRAMFS_ROOT}/init"
    mknod -m 600 "${INITRAMFS_ROOT}/dev/console" c 5 1
    mknod -m 666 "${INITRAMFS_ROOT}/dev/null" c 1 3

    echo "[CONTAINER] Packaging QY7 initramfs.cpio.gz..."
    cd "${INITRAMFS_ROOT}"
    find . -exec touch -h -d "@${SOURCE_DATE_EPOCH}" {} +
    find . -print0 | LC_ALL=C sort -z | cpio --reproducible --null -ov --format=newc | gzip -n -9 > /out/qy7-kernel/initramfs.cpio.gz

    mkdir -p "${BUILD_DIR}"
    tar -xf "/cache/${KERNEL_TAR}" -C "${BUILD_DIR}"
    cd "${BUILD_DIR}/linux-${KERNEL_VER}"

    echo "[CONTAINER] Copying files..."
    cp -R /src/files/. "${BUILD_DIR}/linux-${KERNEL_VER}/"

    echo "[CONTAINER] Applying patches..."
    for p in /src/patches/*.patch; do
        echo "  Applying $(basename "$p")"
        patch -p1 < "$p"
    done

    export ARCH=sh
    export CROSS_COMPILE=sh4-linux-gnu-

    echo "[CONTAINER] Configuring QY7 via allnoconfig + fragments..."
    make allnoconfig
    ./scripts/kconfig/merge_config.sh -m .config /src/configs/common.fragment /src/configs/qy7.fragment
    echo "CONFIG_INITRAMFS_SOURCE=\"/out/qy7-kernel/initramfs.cpio.gz\"" >> .config
    echo "CONFIG_INITRAMFS_COMPRESSION_GZIP=y" >> .config
    make olddefconfig

    verify_config /src/configs/common.fragment .config
    verify_config /src/configs/qy7.fragment .config
    cp .config /out/qy7-kernel/.config

    echo "[CONTAINER] Compiling QY7 zImage..."
    make -j"$(nproc)" zImage
    cp arch/sh/boot/zImage /out/qy7-kernel/zImage
    cp System.map /out/qy7-kernel/System.map
    cp vmlinux /out/qy7-kernel/vmlinux
    echo "[CONTAINER] QY7 build complete."
}

# Function to build QY8
build_qy8() {
    echo "================================================================="
    echo " [CONTAINER] Building Clarion QY8 (ARMv7 Cortex-A9)"
    echo "================================================================="
    local BUILD_DIR="/tmp/qy8_build"
    local INITRAMFS_ROOT="/tmp/qy8_initramfs"
    rm -rf "${BUILD_DIR}" "${INITRAMFS_ROOT}"
    mkdir -p "${INITRAMFS_ROOT}"/{bin,sbin,dev,proc,sys,tmp,etc,root}

    # Fetch the pinned Debian trixie BusyBox for armhf, with snapshot fallback.
    cd /tmp
    BUSYBOX_DEB="/tmp/busybox-static_1.37.0-6+b9_armhf.deb"
    BUSYBOX_URL="https://deb.debian.org/debian/pool/main/b/busybox/busybox-static_1.37.0-6+b9_armhf.deb"
    BUSYBOX_SNAPSHOT_URL="https://snapshot.debian.org/file/188a1b20b6150354ee95a5a6405d826e3e6fdaa5"
    BUSYBOX_SHA256="8b35210e08d559ecc0ddb660dd96f6f9694f69eb27f1dc608f5eeda56d94509e"
    python3 - "${BUSYBOX_URL}" "${BUSYBOX_SNAPSHOT_URL}" "${BUSYBOX_DEB}" "${BUSYBOX_SHA256}" <<'"'"'PY'"'"'
import hashlib
import shutil
import sys
import urllib.request

primary_url, snapshot_url, target, expected = sys.argv[1:5]
last_error = None
for source, url in (("deb.debian.org", primary_url), ("snapshot.debian.org", snapshot_url)):
    try:
        with urllib.request.urlopen(url) as response, open(target, "wb") as output:
            shutil.copyfileobj(response, output)
        with open(target, "rb") as package:
            actual = hashlib.sha256(package.read()).hexdigest()
        print("[CONTAINER] busybox-static source=" + source + " sha256=" + actual)
        if actual != expected:
            raise ValueError("SHA-256 mismatch: " + actual)
        break
    except Exception as error:
        last_error = error
        print("[CONTAINER] busybox-static source failed: " + source + ": " + str(error), file=sys.stderr)
else:
    raise SystemExit("all BusyBox sources failed validation: " + str(last_error))
PY
    mkdir -p /tmp/bb_unpack_arm
    dpkg-deb -x "${BUSYBOX_DEB}" /tmp/bb_unpack_arm

    BUSYBOX_BIN="$(find /tmp/bb_unpack_arm -type f -name busybox -print -quit)"
    cp "${BUSYBOX_BIN}" "${INITRAMFS_ROOT}/bin/busybox"
    chmod 755 "${INITRAMFS_ROOT}/bin/busybox"
    for app in [ [[ ash awk basename cat chmod chown clear cp cut date dd df devmem dmesg \
               echo env expr false find free grep head hexdump hostname id kill ln \
               ls md5sum mkdir mknod mktemp mount mv pidof ping printenv printf ps \
               pwd readlink reboot rm rmdir sed sh sha256sum sleep sort stat sync \
               tail tar test touch tr true umount uname uniq uptime vi wc which whoami \
               ifconfig route ip microcom stty nc; do
        ln -sf busybox "${INITRAMFS_ROOT}/bin/${app}"
    done
    install -m 755 /src/initramfs/shutdown "${INITRAMFS_ROOT}/sbin/shutdown"
    install -m 755 /src/initramfs/can1-boot "${INITRAMFS_ROOT}/sbin/can1-boot"

    echo "[CONTAINER] Compiling QY8 /init..."
    arm-linux-gnueabihf-gcc -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 \
        -O2 -static -Wall /src/initramfs/init.c -o "${INITRAMFS_ROOT}/init"
    mknod -m 600 "${INITRAMFS_ROOT}/dev/console" c 5 1
    mknod -m 666 "${INITRAMFS_ROOT}/dev/null" c 1 3

    echo "[CONTAINER] Packaging QY8 initramfs.cpio.gz..."
    cd "${INITRAMFS_ROOT}"
    find . -exec touch -h -d "@${SOURCE_DATE_EPOCH}" {} +
    find . -print0 | LC_ALL=C sort -z | cpio --reproducible --null -ov --format=newc | gzip -n -9 > /out/qy8-kernel/initramfs.cpio.gz

    echo "[CONTAINER] Compiling Device Tree Source..."
    cpp -nostdinc -I/src/dts -undef -x assembler-with-cpp /src/dts/clarion-qy8-g218.dts /tmp/clarion-qy8-g218.dts.preprocessed
    dtc -I dts -O dtb -o /out/qy8-kernel/clarion-qy8-g218.dtb /tmp/clarion-qy8-g218.dts.preprocessed

    mkdir -p "${BUILD_DIR}"
    tar -xf "/cache/${KERNEL_TAR}" -C "${BUILD_DIR}"
    cd "${BUILD_DIR}/linux-${KERNEL_VER}"

    echo "[CONTAINER] Copying files..."
    cp -R /src/files/. "${BUILD_DIR}/linux-${KERNEL_VER}/"

    echo "[CONTAINER] Applying patches..."
    for p in /src/patches/*.patch; do
        echo "  Applying $(basename "$p")"
        patch -p1 < "$p"
    done

    export ARCH=arm
    export CROSS_COMPILE=arm-linux-gnueabihf-

    echo "[CONTAINER] Configuring QY8 via allnoconfig + fragments..."
    make allnoconfig
    ./scripts/kconfig/merge_config.sh -m .config /src/configs/common.fragment /src/configs/qy8.fragment
    echo "CONFIG_INITRAMFS_SOURCE=\"/out/qy8-kernel/initramfs.cpio.gz\"" >> .config
    echo "CONFIG_INITRAMFS_COMPRESSION_GZIP=y" >> .config
    make olddefconfig

    verify_config /src/configs/common.fragment .config /src/configs/qy8.fragment
    verify_config /src/configs/qy8.fragment .config
    cp .config /out/qy8-kernel/.config

    echo "[CONTAINER] Compiling QY8 zImage..."
    make -j"$(nproc)" zImage
    cp arch/arm/boot/zImage /out/qy8-kernel/zImage
    cat /out/qy8-kernel/zImage /out/qy8-kernel/clarion-qy8-g218.dtb > /out/qy8-kernel/zImage-dtb
    echo "[CONTAINER] QY8 build complete."
}

if [ "${TARGET}" = "qy8" ] || [ "${TARGET}" = "all" ]; then
    build_qy8
fi

if [ "${TARGET}" = "qy7" ] || [ "${TARGET}" = "all" ]; then
    install_qy7_toolchain
    build_qy7
fi
'

echo "================================================================="
echo " Kernel Build Script Complete"
echo "================================================================="
