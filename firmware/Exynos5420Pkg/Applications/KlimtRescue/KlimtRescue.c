/** @file
  KlimtRescue - One-shot rescue application for Samsung Galaxy Tab S 8.4 Wi-Fi
  (SM-T700 / klimtwifi / Exynos 5420).

  Purpose: the Samsung S-Boot warm-reboot flag (PMU INFORM3 @ 0x1004080C,
  0x12345670|mode, mode 4 = RECOVERY - see kernel sec-reboot.c) survives warm
  resets. If the device is stuck booting the recovery partition (our UEFI),
  this app clears the flag and warm-resets, so S-Boot boots the normal BOOT
  partition (Android) again.

  Boot path: place this file as \EFI\BOOT\BOOTARM.EFI on a FAT32 microSD.
  The edk2 BDS enumerates removable media boot options; it runs after the
  ChagallUiApp dashboard exits (Power/Esc) or directly if it is first in
  the boot order.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

//
// Samsung Exynos 5420 PMU INFORM3 (reboot mode flag, see sec-reboot.c)
//
#define EXYNOS5420_PMU_BASE       0x10040000U
#define PMU_INFORM3_OFFSET        0x080CU
#define REBOOT_MODE_PREFIX        0x12345670U
#define REBOOT_MODE_NONE          0x0U

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32  Inform3;

  Inform3 = MmioRead32 (EXYNOS5420_PMU_BASE + PMU_INFORM3_OFFSET);

  Print (L"\r\nSamsungurface RT - KlimtRescue\r\n");
  Print (L"INFORM3 = 0x%08x\r\n", Inform3);

  // Clear the warm reboot mode flag (0x12345670|0 = REBOOT_MODE_NONE)
  MmioWrite32 (EXYNOS5420_PMU_BASE + PMU_INFORM3_OFFSET, REBOOT_MODE_PREFIX | REBOOT_MODE_NONE);
  Print (L"Reboot mode flag cleared -> NORMAL boot\r\n");
  Print (L"Rebooting to Android in 2 seconds...\r\n");

  MicroSecondDelay (2000000);

  // EfiResetCold on this platform goes through ExynosResetLib, which
  // rewrites INFORM3 = 0x12345670|0 then asserts SWRESET.
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);

  // Should not return; loop defensively if it does.
  CpuDeadLoop ();
  return EFI_SUCCESS;
}
