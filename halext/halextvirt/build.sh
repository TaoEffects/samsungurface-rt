#!/bin/sh
# Build halextvirt.dll on macOS/Linux with clang + lld-link (no Visual Studio).
# Modele : halextmct/build.sh (proven on this toolchain). INIT_TRACE toujours ON :
# les breadcrumbs HEI (doc 40) restent l'observateur de chargement meme avec le
# v5B (le bugcheck visible ne dit PAS si l'extension a ete chargee).
set -e
cd "$(dirname "$0")"

WINSDK=${WINSDK:-$HOME/s2/winsdk/splat}
OUT=${OUT:-build}
mkdir -p "$OUT"

CFLAGS="--target=thumbv7-pc-windows-msvc -fms-extensions -fms-compatibility
  -O1 -fno-stack-protector -I.
  -isystem $WINSDK/crt/include -isystem $WINSDK/sdk/include/shared
  -isystem $WINSDK/sdk/include/ucrt -isystem $WINSDK/sdk/include/um
  -D_ARM_=1 -D_KERNEL_MODE -D_ARM_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1
  -DNTDDI_VERSION=0x06030000 -D_WIN32_WINNT=0x0603
  -DINIT_TRACE=1
  -Wno-microsoft -Wno-pragma-pack -Wno-ignored-attributes -Wno-unknown-pragmas -Wno-visibility -Wno-ignored-pragma-intrinsic"

clang $CFLAGS ${EXTRA_CFLAGS:-} -c halextvirt.c -o "$OUT/halextvirt.obj"
clang $CFLAGS ${EXTRA_CFLAGS:-} -c halextapi.c -o "$OUT/halextapi.obj"

lld-link /DRIVER /DLL /RELEASE /SUBSYSTEM:NATIVE /MACHINE:ARM /ENTRY:HalExtensionInit \
  /NODEFAULTLIB /OUT:"$OUT/halextvirt.dll" \
  "$OUT/halextvirt.obj" "$OUT/halextapi.obj" ntoskrnl.lib

# Test-sign (bcdedit /set testsigning on is set in the kit BCD).
# The certificate needs the code signing and HAL extension
# (1.3.6.1.4.1.311.61.5.1) EKUs.
SIGN=${SIGN:-$HOME/s2/winsdk/testsign/testsign}
if [ -f "$SIGN.key" ]; then
  osslsigncode sign -certs "$SIGN.crt" -key "$SIGN.key" -h sha256 \
    -in "$OUT/halextvirt.dll" -out "$OUT/halextvirt.signed.dll" > /dev/null
  mv "$OUT/halextvirt.signed.dll" "$OUT/halextvirt.dll"
else
  echo "warning: $SIGN.key not found, halextvirt.dll is unsigned"
fi

cp halextvirt.inf "$OUT/"
echo "$OUT/halextvirt.dll $OUT/halextvirt.inf"
