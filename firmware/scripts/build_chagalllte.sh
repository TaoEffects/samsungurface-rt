#!/usr/bin/env bash
#
# Build & Package Script for Samsung Galaxy Tab S 10.5 LTE (SM-T805Y / chagalllte)
# ARM32 EDK2 UEFI Firmware (Exynos5420Pkg)
#
# Prerequisites (Ubuntu / Debian / WSL2):
#   sudo apt-get update
#   sudo apt-get install -y build-essential uuid-dev iasl git nasm python3 \
#       gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi
#
# Usage:
#   ./scripts/build_chagalllte.sh [DEBUG|RELEASE]
#
set -euo pipefail

BUILD_TARGET="${1:-DEBUG}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_ROOT="${BUILD_ROOT:-${HOME}/edk2-chagalllte}"
EDK2_DIR="${EDK2_DIR:-${BUILD_ROOT}/edk2}"
OUT_DIR="${PROJECT_ROOT}/output"

echo "=== Exynos5420Pkg (SM-T805Y / chagalllte) ARM32 EDK2 Build ==="
echo "  PROJECT_ROOT : ${PROJECT_ROOT}"
echo "  BUILD_ROOT   : ${BUILD_ROOT}"
echo "  EDK2_DIR     : ${EDK2_DIR}"
echo "  BUILD_TARGET : ${BUILD_TARGET}"

mkdir -p "${BUILD_ROOT}"
ln -sfn "${PROJECT_ROOT}/Exynos5420Pkg" "${BUILD_ROOT}/Exynos5420Pkg"

# 1. Verify ARM32 cross-compile
export GCC5_ARM_PREFIX="${GCC5_ARM_PREFIX:-arm-linux-gnueabi-}"
if ! command -v "${GCC5_ARM_PREFIX}gcc" >/dev/null 2>&1; then
    echo "ERROR: ${GCC5_ARM_PREFIX}gcc not found. Install gcc-arm-linux-gnueabi." >&2
    exit 1
fi

# 2. Clone upstream EDK2 if not present (zero external Exynos repos required)
if [ ! -d "${EDK2_DIR}" ]; then
    echo "Cloning upstream edk2 (edk2-stable202408)..."
    git clone --depth 1 --branch edk2-stable202408 https://github.com/tianocore/edk2.git "${EDK2_DIR}"
    git -C "${EDK2_DIR}" submodule update --init \
        ArmPkg/Library/ArmSoftFloatLib/berkeley-softfloat-3 \
        BaseTools/Source/C/BrotliCompress/brotli \
        MdeModulePkg/Library/BrotliCustomDecompressLib/brotli \
        MdePkg/Library/BaseFdtLib/libfdt \
        MdePkg/Library/MipiSysTLib/mipisyst
fi

# 3. Build EDK2 BaseTools if needed
export PYTHON_COMMAND="${PYTHON_COMMAND:-python3}"
if [ ! -x "${EDK2_DIR}/BaseTools/Source/C/bin/GenFv" ]; then
    echo "Building EDK2 BaseTools..."
    make -C "${EDK2_DIR}/BaseTools/Source/C" -j"$(nproc)"
fi

# 4. Configure EDK2 workspace & PACKAGES_PATH (space-free native Linux paths)
export WORKSPACE="${EDK2_DIR}"
export PACKAGES_PATH="${EDK2_DIR}:${BUILD_ROOT}"
export EDK_TOOLS_PATH="${EDK2_DIR}/BaseTools"

cd "${EDK2_DIR}"
set +u
# shellcheck disable=SC1091
source "${EDK2_DIR}/edksetup.sh" BaseTools
set -u

# 5. Compile ARM32 UEFI firmware
echo "Building Exynos5420Pkg/chagalllte.dsc (${BUILD_TARGET}, ARM, GCC5)..."
build \
    -n "$(nproc)" \
    -a ARM \
    -t GCC5 \
    -p Exynos5420Pkg/chagalllte.dsc \
    -b "${BUILD_TARGET}"

FD_PATH="${WORKSPACE}/Build/Exynos5420-ARM/${BUILD_TARGET}_GCC5/FV/CHAGALLLTE_UEFI.fd"
if [ ! -f "${FD_PATH}" ]; then
    echo "ERROR: Expected FD not found at ${FD_PATH}" >&2
    exit 1
fi

# 6. Package into flashable SM-T805Y boot.img (4 KB zImage stub + SEANDROIDENFORCE)
mkdir -p "${OUT_DIR}"
cp -f "${FD_PATH}" "${OUT_DIR}/CHAGALLLTE_UEFI.fd"
python3 "${SCRIPT_DIR}/pack_bootimg.py" \
    --fd "${FD_PATH}" \
    --out-zimage "${OUT_DIR}/chagalllte-uefi-zImage" \
    --out "${OUT_DIR}/chagalllte-uefi-boot.img"

echo ""
echo "=== Build Complete ==="
echo "  FD       : ${FD_PATH}"
echo "  zImage   : ${OUT_DIR}/chagalllte-uefi-zImage"
echo "  boot.img : ${OUT_DIR}/chagalllte-uefi-boot.img"
echo ""
echo "Safe TWRP Flashing Reminder:"
echo "  1. Backup stock BOOT (/dev/block/mmcblk0p9) in TWRP first!"
echo "  2. Flash chagalllte-uefi-boot.img to the Boot partition in TWRP."
echo "  3. Recovery combo if hang: Vol Down + Power (8s), then immediately Vol Up + Home + Power."
