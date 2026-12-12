# edk2-chagalllte — Standalone ARM32 EDK2 UEFI for Samsung Galaxy Tab S 10.5 LTE (`SM-T805Y`)

Standalone **ARM32** EDK2 UEFI firmware (`Exynos5420Pkg`) for the **Samsung Galaxy Tab S 10.5 LTE** (`SM-T805Y` / `chagalllte`, Samsung Exynos 5420 octa-core big.LITTLE, 4× Cortex-A15 + 4× Cortex-A7, 3 GB LPDDR3, 2560×1600 Super AMOLED).

> **100% Standalone:** Depends **only** on upstream [tianocore/edk2 (`edk2-stable202408`)](https://github.com/tianocore/edk2). No third-party Exynos UEFI forks or binary blobs required.

---

## Screenshots (Native 2560×1600 Framebuffer Captures)

| Custom UEFI Easy Mode Dashboard (`ChagallUiApp`) |
|---|
| ![ChagallUiApp Easy Mode Dashboard](docs/screenshots/uefi-chagall-dashboard.png) |

| UEFI Setup & Boot Manager | UEFI Shell (`dw_mmc0` eMMC + `dw_mmc2` microSD) |
|---|---|
| ![UEFI Setup Menu](docs/screenshots/uefi-setup-menu.png) | ![UEFI Shell Storage](docs/screenshots/uefi-shell-storage.png) |

| ACPI 6.0 DSDT (`acpiview -s DSDT`: 0 Errors / 0 Warnings) |
|---|
| ![UEFI acpiview DSDT](docs/screenshots/uefi-acpiview-dsdt.png) |

---

## Hardware Support Status (`SM-T805Y` / `chagalllte`)

| Subsystem | UEFI Driver (`Exynos5420Pkg`) | Status on Real Silicon |
|---|---|---|
| **Boot Shim & MMU/VFPv4** | `scripts/pack_bootimg.py` + `chagalllteLib` | ✅ Verified — boots directly from Samsung S-Boot (`mmcblk0p9`), disables WDT, enables NEON/VFPv4 |
| **Display (2560×1600 Super AMOLED)** | `SimpleFbDxe` + FIMD1 GRAM keep-alive | ✅ Verified — native 2560×1600 32-bpp GOP (`0x46000000`) |
| **CPU Frequency & PMIC** | `CpuFreqDxe` (`HSI2C3` → `S2MPS11 BUCK2` + APLL) | ✅ Verified — scales Cortex-A15 cluster to `1.2 GHz` (`VDD_ARM` `1062.5 mV`) with PMIC readback |
| **SMBIOS Tables** | `SmbiosPlatformDxe` + `SmbiosDxe` | ✅ Verified — populates Type 0/1/2/3/4/7/16/17/19/32 (`Galaxy Tab S 10.5 LTE`, Exynos 5420, 3 GB RAM) |
| **System Timer (Boot & Runtime)** | `MctTimerDxe` + `MctTimerLib` + `MctRuntimeTimerLib` | ✅ Verified — 24 MHz Exynos 5420 MCT; virtualized runtime `TimerLib` |
| **4-Core Cortex-A15 SMP** | `MpParkDxe` (`Park.S` + ACPI 6.0 MADT) | ✅ Verified — ARM MP Parking Protocol v1; all 3 secondary Cortex-A15 cores park cleanly (`MPIDR 0x80000001..3`) |
| **ACPI 6.0 Tables** | `AcpiTables` (`FACP`, `MADT`, `GTDT`, `CSRT`, `DSDT`) | ✅ Verified — `acpiview` 0 Errors / 0 Warnings |
| **Internal eMMC (`dw_mmc0`)** | `DwMmcHcDxe` (IDMAC + eMMCP SMU bypass) | ✅ Verified — full hardware read/write (`0x12200000`) |
| **External microSD (`dw_mmc2`)** | `DwMmcHcDxe` + `S2MPS11 LDO13/LDO19` + `GPY2(0)` | ✅ Verified — FAT32/ESP boot & UEFI Shell volume access (`0x12220000`) |
| **Touchscreen (Synaptics `s5710`)** | `TouchDxe` (`I2C0 0x20`, `GPX1_6`, `LDO24/LDO32`) | ✅ Verified — `EFI_ABSOLUTE_POINTER_PROTOCOL` + UEFI Setup touch navigation |
| **Hardware Buttons** | `KeypadDxe` (`GPX0_2/3/5`, `GPX2_2`) | ✅ Verified — VolUp / VolDown / Home / Power navigation in UEFI |
| **Live USB Debug & Log (`1209:0001`)** | `UsbFnDxe` (`DWC3 0x12000000`) + `UsbLogDxe` | ✅ Verified — live RAM log streaming, peek/poke/dump, reboot (`normal`/`recovery`/`download`), Shell input, FAT file transfer |
| **Custom UEFI Dashboard** | `ChagallUiApp` (GOP 2D + TMU + HSI2C3 + `LOG_RING`) | ✅ Verified — live CPU/LPDDR3 clocks, 4-core bars, VDD_ARM voltage, red/cyan CPU & GPU thermal graphs, eMMC read speed, live verbose log console, and Boot Sequence (Windows 10 / postmarketOS / TWRP / Shell) |
| **Power / Reset** | `ExynosResetLib` | ✅ Verified — PMU warm / recovery / download reboot; persistent log ring at `0x9E000000` |

---

## Repository Layout

```text
.
├── Exynos5420Pkg/             # Standalone ARM32 EDK2 platform package
│   ├── AcpiTables/            # FACP, MADT, GTDT, CSRT, DSDT
│   ├── Applications/          # Diagnostic UEFI applications
│   ├── Drivers/               # CpuFreqDxe, DwMmcHcDxe, KeypadDxe, MctTimerDxe, MpParkDxe,
│   │                          # SimpleFbDxe, SmbiosPlatformDxe, TouchDxe, UsbFnDxe, UsbLogDxe
│   ├── Include/               # ExynosLogRing.h (0x40F00000), ExynosOsLog.h (0x9E000000)
│   ├── Library/               # chagalllteLib, ExynosResetLib, MctTimerLib, MctRuntimeTimerLib, SerialPortLib
│   ├── Exynos5420Pkg.dec
│   ├── chagalllte.dsc
│   └── chagalllte.fdf
├── docs/                      # Memory map & native UEFI screenshots
└── scripts/
    ├── build_chagalllte.sh    # One-command ARM32 EDK2 build + boot.img packager
    ├── pack_bootimg.py        # Standalone SM-T805Y boot.img packager (zImage sanitizer + SEANDROIDENFORCE)
    ├── usbdbg.py              # Host USB debug client (ping/peek/poke/dump/reboot/volumes/pull/push/type/key)
    ├── usblog.py              # Live UEFI RAM log streamer over USB 1209:0001
    ├── extract_logs.py        # Unified UEFI + TWRP diagnostic bundle & screenshot collector
    ├── fb2png.py              # Raw 2560x1600 BGRA framebuffer to PNG converter
    └── ci-build-uefi.yml      # GitHub Actions CI template
```

---

## Building from Source (Linux / WSL2)

### Prerequisites (Ubuntu 24.04 / Debian)
```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential uuid-dev iasl git nasm python3 \
  gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi
```

### Build & Package
```bash
./scripts/build_chagalllte.sh DEBUG
```
(Pass `RELEASE` instead of `DEBUG` for a release build.)

This automatically:
1. Clones `tianocore/edk2` (`edk2-stable202408`) and required submodules into `~/edk2-chagalllte/edk2` (if not already present).
2. Compiles EDK2 `BaseTools`.
3. Builds `Exynos5420Pkg/chagalllte.dsc` (`-a ARM -t GCC5`).
4. Packages `output/chagalllte-uefi-boot.img` (~2.1 MiB, with 4 KB ARM32 zImage sanitizer stub + `SEANDROIDENFORCE` trailer).

---

## Flashing Safely (TWRP Recovery)

> [!CAUTION]
> Always back up your stock `BOOT` partition (`/dev/block/mmcblk0p9`) in TWRP before flashing, and verify the `BOOT` symlink and SHA-256 readback before rebooting.

```bash
# 1. Verify BOOT symlink points to /dev/block/mmcblk0p9
adb shell readlink -f /dev/block/platform/dw_mmc.0/by-name/BOOT

# 2. Backup stock boot partition
adb shell dd if=/dev/block/mmcblk0p9 of=/external_sd/stock-boot-backup.img bs=4096

# 3. Push, flash, and SHA-256 verify UEFI boot.img
adb push output/chagalllte-uefi-boot.img /tmp/uefi-boot.img
adb shell "dd if=/tmp/uefi-boot.img of=/dev/block/mmcblk0p9 bs=4096 conv=fsync && sync"
sha256sum output/chagalllte-uefi-boot.img
adb shell "head -c $(stat -c%s output/chagalllte-uefi-boot.img) /dev/block/mmcblk0p9 | sha256sum"

# 4. Reboot into UEFI
adb reboot
```

**Emergency Recovery:** Hold **VolDown + Power (8 s)** to force power off, then immediately hold **VolUp + Home + Power** to enter TWRP Recovery.

---

## Host USB Debugging (`1209:0001`)

While in UEFI (or the UEFI Shell), the tablet exposes a custom USB device (`1209:0001`):
- **Interface 0 (`0x81`):** Live UEFI RAM log ring (`scripts/usblog.py`)
- **Interface 1 (`0x02`/`0x82`):** Live memory peek/poke/dump, reboot, UEFI Shell typing, FAT volume file push/pull (`scripts/usbdbg.py`)

```bash
python3 scripts/usbdbg.py ping
python3 scripts/usbdbg.py reboot recovery
python3 scripts/usbdbg.py type "acpiview -s DSDT" --enter
python3 scripts/extract_logs.py --out logs/capture
```

---

## Credits & References
- [Tianocore EDK2](https://github.com/tianocore/edk2) (`edk2-stable202408`)
- Exynos 5420 / `chagalllte` open-source kernel & board definitions for verified GPIO, PMIC (`S2MPS11`), FIMD1, and Synaptics RMI4 wiring

## License
Released under the **BSD-2-Clause-Patent** license (matching EDK2). See [`LICENSE`](LICENSE).
