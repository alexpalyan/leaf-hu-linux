#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

# ==============================================================================
# Packaging Script for Clarion Linux Card Distribution
# ==============================================================================
# Creates out/clarion-linux-card-<DATE>.tar.gz containing:
# - leaf-hu-linux/ (clean git-tracked source tree)
# - linux-card.img.gz (compressed bootable SD card image)
# - SHA256SUMS (hashes of raw .img and compressed .img.gz)
# ==============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}"

OUT_DIR="${OUT_DIR:-${SCRIPT_DIR}/out}"
CARD_IMG="${1:-${OUT_DIR}/linux-card.img}"
DATE_STR="$(date +%Y%m%d)"
TAR_NAME="${PACKAGE_NAME:-clarion-linux-card-${DATE_STR}.tar.gz}"
PKG_OUT="${OUT_DIR}/${TAR_NAME}"

if [ ! -f "${CARD_IMG}" ]; then
    echo "ERROR: SD card image not found: ${CARD_IMG}" >&2
    echo "Please run ./build.sh first or pass image path as argument." >&2
    exit 1
fi

echo "================================================================="
echo " Packaging Clarion Linux Card Distribution"
echo " Image source: ${CARD_IMG}"
echo " Destination archive: ${PKG_OUT}"
echo "================================================================="

STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/clarion-pkg-XXXXXX")"
trap 'rm -rf "${STAGE_DIR}"' EXIT

mkdir -p "${STAGE_DIR}/leaf-hu-linux" "${OUT_DIR}"

# 1. Export clean git-tracked files
echo "[1/5] Exporting clean git-tracked source files..."
(cd "${REPO_ROOT}" && git archive --prefix=leaf-hu-linux/ HEAD) | tar -x -C "${STAGE_DIR}"

# 2. Quality guard check: ensure no Cyrillic, no T28x, no host paths, no legacy repo names
echo "[2/5] Running quality guard checks on package contents..."
python3 -c '
import os, sys, re

cyr_re = re.compile(r"[\u0400-\u04FF]")
t28x_re = re.compile(r"[Tt]" + r"28[0-9]")
tmp_pattern = "/private" + "/tmp"
hutool_pattern = "hu" + "-tool"

target_dir = sys.argv[1]
errors = []

for root, dirs, files in os.walk(target_dir):
    for f in files:
        if f.endswith((".png", ".bin", ".gz", ".tar", ".img", ".pyc")):
            continue
        path = os.path.join(root, f)
        relpath = os.path.relpath(path, target_dir)
        try:
            with open(path, "r", encoding="utf-8") as fp:
                for idx, line in enumerate(fp, 1):
                    if cyr_re.search(line):
                        errors.append(f"Cyrillic character at {relpath}:{idx}: {line.strip()}")
                    if relpath == "package.sh":
                        continue
                    if t28x_re.search(line):
                        errors.append(f"Task reference at {relpath}:{idx}: {line.strip()}")
                    if tmp_pattern in line:
                        errors.append(f"Host path at {relpath}:{idx}: {line.strip()}")
                    if hutool_pattern in line:
                        errors.append(f"Internal reference at {relpath}:{idx}: {line.strip()}")
        except Exception as e:
            errors.append(f"Error reading {relpath}: {e}")

if errors:
    print("FATAL ERROR: Quality guard check failed! Found forbidden patterns:", file=sys.stderr)
    for err in errors:
        print(f"  {err}", file=sys.stderr)
    sys.exit(1)

print("Quality guard check PASSED: No Cyrillic, no task IDs, no host paths, no internal references.")
' "${STAGE_DIR}/leaf-hu-linux"

# 3. Compress the validated SD card image
echo "[3/5] Compressing SD card image with gzip -9..."
gzip -c -9 "${CARD_IMG}" > "${STAGE_DIR}/linux-card.img.gz"

# 4. Generate SHA256SUMS for both .img and .img.gz
echo "[4/5] Calculating SHA-256 checksums..."
IMG_BASENAME="$(basename "${CARD_IMG}")"

if command -v sha256sum >/dev/null 2>&1; then
    IMG_SHA=$(sha256sum "${CARD_IMG}" | awk '{print $1}')
    GZ_SHA=$(sha256sum "${STAGE_DIR}/linux-card.img.gz" | awk '{print $1}')
else
    IMG_SHA=$(shasum -a 256 "${CARD_IMG}" | awk '{print $1}')
    GZ_SHA=$(shasum -a 256 "${STAGE_DIR}/linux-card.img.gz" | awk '{print $1}')
fi

cat << EOF > "${STAGE_DIR}/SHA256SUMS"
${IMG_SHA}  ${IMG_BASENAME}
${GZ_SHA}  linux-card.img.gz
EOF

cat "${STAGE_DIR}/SHA256SUMS"

# 5. Create final distribution archive
echo "[5/5] Creating distribution archive ${PKG_OUT}..."
tar -czf "${PKG_OUT}" -C "${STAGE_DIR}" leaf-hu-linux linux-card.img.gz SHA256SUMS

ARCHIVE_BYTES=$(wc -c < "${PKG_OUT}" | tr -d ' ')
ARCHIVE_MB=$(( ARCHIVE_BYTES / 1024 / 1024 ))

echo ""
echo "================================================================="
echo " Packaging complete!"
echo " Archive: ${PKG_OUT}"
echo " Size: ${ARCHIVE_BYTES} bytes (~${ARCHIVE_MB} MiB)"
echo " Contents list:"
tar -tzf "${PKG_OUT}"
echo "================================================================="
