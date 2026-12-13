/** @file
  Runtime-safe ResetSystemLib for Samsung Exynos 5420 (SM-T805Y / chagalllte).

  Uses the Exynos 5420 PMU (0x10040000):
    - Cold / Warm Reset : INFORM2=0x12345678, INFORM3=0x12345670|mode, SWRESET=1 (+0x0400)
    - Platform Specific : L"download" (mode 1) or L"recovery" (mode 4)
    - Shutdown          : Clear PS_HOLD_CONTROL bit 8 (+0x330C); fallback to LPM reboot if on charger

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

#define EXYNOS_PMU_SIZE         SIZE_64KB
#define EXYNOS_PMU_SWRESET      0x0400
#define EXYNOS_PMU_INFORM2      0x0808
#define EXYNOS_PMU_INFORM3      0x080C
#define EXYNOS_PS_HOLD_CONTROL  0x330C
#define PS_HOLD_DATA_HIGH       BIT8

#define INFORM2_NO_LPM          0x12345678U
#define INFORM2_LPM             0x00000000U
#define REBOOT_MODE_PREFIX      0x12345670U
#define REBOOT_MODE_NONE        0U
#define REBOOT_MODE_DOWNLOAD    1U
#define REBOOT_MODE_RECOVERY    4U

#define POWER_OFF_SPINS         200000000U

STATIC UINTN      mPmuBase                   = 0;
STATIC EFI_EVENT  mVirtualAddressChangeEvent = NULL;

STATIC
VOID
ExynosSwReset (
  IN UINT32  Inform2,
  IN UINT32  Mode
  )
{
  MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM2, Inform2);
  MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM3, REBOOT_MODE_PREFIX | Mode);
  MmioWrite32 (mPmuBase + EXYNOS_PMU_SWRESET, 0x1);
  CpuDeadLoop ();
}

VOID
EFIAPI
ResetCold (
  VOID
  )
{
  ExynosSwReset (INFORM2_NO_LPM, REBOOT_MODE_RECOVERY);  // v6H : revenir a l UEFI (RECOVERY) donc a Windows
}

VOID
EFIAPI
ResetWarm (
  VOID
  )
{
  ExynosSwReset (INFORM2_NO_LPM, REBOOT_MODE_RECOVERY);  // v6H : revenir a l UEFI (RECOVERY) donc a Windows
}

VOID
EFIAPI
ResetShutdown (
  VOID
  )
{
  volatile UINT32  Spin;

  MmioAnd32 (mPmuBase + EXYNOS_PS_HOLD_CONTROL, ~PS_HOLD_DATA_HIGH);
  for (Spin = 0; Spin < POWER_OFF_SPINS; Spin++) {
  }

  // Charger is holding power up -> reboot into S-Boot charging screen
  ExynosSwReset (INFORM2_LPM, REBOOT_MODE_NONE);
}

VOID
EFIAPI
ResetPlatformSpecific (
  IN UINTN  DataSize,
  IN VOID   *ResetData
  )
{
  CONST CHAR16  *Mode;
  UINT32        RebootMode;

  Mode       = (CONST CHAR16 *)ResetData;
  RebootMode = REBOOT_MODE_NONE;

  if ((Mode != NULL) && (DataSize >= sizeof (L"download"))) {
    if (StrnCmp (Mode, L"download", 8) == 0) {
      RebootMode = REBOOT_MODE_DOWNLOAD;
    } else if (StrnCmp (Mode, L"recovery", 8) == 0) {
      RebootMode = REBOOT_MODE_RECOVERY;
    }
  }

  ExynosSwReset (INFORM2_NO_LPM, RebootMode);
}

VOID
EFIAPI
ResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  switch (ResetType) {
    case EfiResetWarm:
      ResetWarm ();
      break;

    case EfiResetCold:
      ResetCold ();
      break;

    case EfiResetShutdown:
      ResetShutdown ();
      break;

    case EfiResetPlatformSpecific:
      ResetPlatformSpecific (DataSize, ResetData);
      break;

    default:
      break;
  }
}

STATIC
VOID
EFIAPI
ExynosResetVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mPmuBase);
}

EFI_STATUS
EFIAPI
ExynosResetLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_PHYSICAL_ADDRESS             Base;
  EFI_STATUS                       Status;

  Base     = (EFI_PHYSICAL_ADDRESS)FixedPcdGet32 (PcdPmuBaseAddress);
  mPmuBase = (UINTN)Base;

  // v6H : tout reset logiciel (registre ACPI, corde Vol+/Vol-) repart en RECOVERY
  // (= notre UEFI) au lieu d Android ; S-Boot lit INFORM2/INFORM3 au demarrage.
  MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM2, INFORM2_NO_LPM);
  MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM3, REBOOT_MODE_PREFIX | REBOOT_MODE_RECOVERY);

  Status = gDS->GetMemorySpaceDescriptor (Base, &Desc);
  if (EFI_ERROR (Status) || (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent)) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    Base,
                    EXYNOS_PMU_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
    if (EFI_ERROR (Status)) {
      return Status;
    }
  } else {
    gDS->SetMemorySpaceCapabilities (
           Base,
           EXYNOS_PMU_SIZE,
           Desc.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
           );
  }

  Status = gDS->SetMemorySpaceAttributes (
                  Base,
                  EXYNOS_PMU_SIZE,
                  EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_NOTIFY,
                ExynosResetVirtualAddressChange,
                NULL,
                &gEfiEventVirtualAddressChangeGuid,
                &mVirtualAddressChangeEvent
                );
}
