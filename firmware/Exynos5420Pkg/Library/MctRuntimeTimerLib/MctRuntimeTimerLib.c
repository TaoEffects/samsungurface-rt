/** @file
  Runtime-safe TimerLib backed by the Exynos 5420 Multi-Core Timer (MCT)
  64-bit global free-running counter (0x101C0000, 24 MHz xxti).

  Marks the 4 KiB MCT MMIO page as EFI_MEMORY_UC | EFI_MEMORY_RUNTIME and
  converts mMctBase on EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE so OS Runtime calls
  (e.g., EfiGetTime via VirtualRealTimeClockLib) never dereference physical
  MMIO addresses after SetVirtualAddressMap().

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

#define EXYNOS_MCT_SIZE   SIZE_4KB
#define MCT_G_CNT_L       0x0100
#define MCT_G_CNT_U       0x0104
#define MCT_G_TCON        0x0240
#define MCT_G_WSTAT       0x024C

#define MCT_G_TCON_START  BIT8
#define MCT_G_WSTAT_TCON  BIT16

STATIC UINTN      mMctBase                   = 0;
STATIC EFI_EVENT  mVirtualAddressChangeEvent = NULL;

STATIC
VOID
MctEnsureStarted (
  VOID
  )
{
  UINT32  Tcon;
  UINT32  Tries;

  // Never mutate MCT control registers at OS runtime; the OS HAL owns MCT.
  if (EfiAtRuntime () || (mMctBase == 0)) {
    return;
  }

  Tcon = MmioRead32 (mMctBase + MCT_G_TCON);
  if ((Tcon & MCT_G_TCON_START) != 0) {
    return;
  }

  MmioWrite32 (mMctBase + MCT_G_TCON, Tcon | MCT_G_TCON_START);
  for (Tries = 0x10000; Tries != 0; Tries--) {
    if ((MmioRead32 (mMctBase + MCT_G_WSTAT) & MCT_G_WSTAT_TCON) != 0) {
      MmioWrite32 (mMctBase + MCT_G_WSTAT, MCT_G_WSTAT_TCON);
      return;
    }
  }
}

STATIC
UINT64
MctReadCounter (
  VOID
  )
{
  UINT32  Hi;
  UINT32  Hi2;
  UINT32  Lo;

  if (mMctBase == 0) {
    return 0;
  }

  Hi2 = MmioRead32 (mMctBase + MCT_G_CNT_U);
  do {
    Hi  = Hi2;
    Lo  = MmioRead32 (mMctBase + MCT_G_CNT_L);
    Hi2 = MmioRead32 (mMctBase + MCT_G_CNT_U);
  } while (Hi != Hi2);

  return LShiftU64 ((UINT64)Hi, 32) | (UINT64)Lo;
}

UINT64
EFIAPI
GetPerformanceCounter (
  VOID
  )
{
  MctEnsureStarted ();
  return MctReadCounter ();
}

UINT64
EFIAPI
GetPerformanceCounterProperties (
  OUT UINT64  *StartValue  OPTIONAL,
  OUT UINT64  *EndValue    OPTIONAL
  )
{
  if (StartValue != NULL) {
    *StartValue = 0;
  }

  if (EndValue != NULL) {
    *EndValue = MAX_UINT64;
  }

  return (UINT64)FixedPcdGet32 (PcdMctFrequencyHz);
}

UINT64
EFIAPI
GetTimeInNanoSecond (
  IN UINT64  Ticks
  )
{
  UINT32  Freq;
  UINT64  Seconds;
  UINT32  Remainder;

  Freq    = FixedPcdGet32 (PcdMctFrequencyHz);
  Seconds = DivU64x32Remainder (Ticks, Freq, &Remainder);

  return MultU64x32 (Seconds, 1000000000U) +
         DivU64x32 (MultU64x32 ((UINT64)Remainder, 1000000000U), Freq);
}

UINTN
EFIAPI
MicroSecondDelay (
  IN UINTN  MicroSeconds
  )
{
  UINT32  TicksPerUs;
  UINT64  Ticks;
  UINT64  Start;

  MctEnsureStarted ();

  TicksPerUs = FixedPcdGet32 (PcdMctFrequencyHz) / 1000000U;
  Ticks      = MultU64x32 ((UINT64)MicroSeconds, TicksPerUs);
  Start      = MctReadCounter ();

  while ((MctReadCounter () - Start) < Ticks) {
  }

  return MicroSeconds;
}

UINTN
EFIAPI
NanoSecondDelay (
  IN UINTN  NanoSeconds
  )
{
  UINT64  Ticks;
  UINT64  Start;

  MctEnsureStarted ();

  Ticks = DivU64x32 (
            MultU64x32 ((UINT64)NanoSeconds, FixedPcdGet32 (PcdMctFrequencyHz)),
            1000000000U
            );
  if (Ticks == 0) {
    Ticks = 1;
  }

  Start = MctReadCounter ();
  while ((MctReadCounter () - Start) < Ticks) {
  }

  return NanoSeconds;
}

STATIC
VOID
EFIAPI
MctRuntimeVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mMctBase);
}

EFI_STATUS
EFIAPI
MctRuntimeTimerLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_PHYSICAL_ADDRESS             Base;
  EFI_STATUS                       Status;

  Base     = (EFI_PHYSICAL_ADDRESS)FixedPcdGet32 (PcdMctBaseAddress);
  mMctBase = (UINTN)Base;

  Status = gDS->GetMemorySpaceDescriptor (Base, &Desc);
  if (EFI_ERROR (Status) || (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent)) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    Base,
                    EXYNOS_MCT_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
    if (EFI_ERROR (Status)) {
      return Status;
    }
  } else {
    gDS->SetMemorySpaceCapabilities (
           Base,
           EXYNOS_MCT_SIZE,
           Desc.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
           );
  }

  Status = gDS->SetMemorySpaceAttributes (
                  Base,
                  EXYNOS_MCT_SIZE,
                  EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_NOTIFY,
                MctRuntimeVirtualAddressChange,
                NULL,
                &gEfiEventVirtualAddressChangeGuid,
                &mVirtualAddressChangeEvent
                );
}
