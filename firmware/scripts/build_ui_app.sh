#!/usr/bin/env bash
set -euo pipefail
export BUILD_ROOT="${HOME}/edk2-chagalllte"
export EDK2_DIR="${BUILD_ROOT}/edk2"
export GCC5_ARM_PREFIX="arm-linux-gnueabi-"
export WORKSPACE="${EDK2_DIR}"
export PACKAGES_PATH="${EDK2_DIR}:${BUILD_ROOT}"
export EDK_TOOLS_PATH="${EDK2_DIR}/BaseTools"
ln -sfn "/mnt/c/Users/ADAM/EDK2 Project/edk2-chagalllte/Exynos5420Pkg" "${BUILD_ROOT}/Exynos5420Pkg"
cd "${EDK2_DIR}"
set +u
source "${EDK2_DIR}/edksetup.sh" BaseTools
set -u
build -n "$(nproc)" -a ARM -t GCC5 -p Exynos5420Pkg/chagalllte.dsc -m Exynos5420Pkg/Applications/ChagallUiApp/ChagallUiApp.inf -b DEBUG
OUT="/mnt/c/Users/ADAM/EDK2 Project/edk2-chagalllte/output"
mkdir -p "${OUT}"
cp -f "${WORKSPACE}/Build/Exynos5420-ARM/DEBUG_GCC5/ARM/ChagallUiApp.efi" "${OUT}/ChagallUiApp.efi"
ls -lh "${OUT}/ChagallUiApp.efi"
sha256sum "${OUT}/ChagallUiApp.efi"
