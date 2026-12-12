/** @file
  TimerLib backed by the Exynos 5420 Multi-Core Timer (MCT) 64-bit global
  free-running counter (0x101C0000, clocked by the 24 MHz xxti crystal).

  Works identically on both Cortex-A15 (big) and Cortex-A7 (LITTLE) clusters
  without depending on TrustZone CNTFRQ initialization.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>

#define MCT_G_CNT_L       0x0100
#define MCT_G_CNT_U       0x0104
#define MCT_G_TCON        0x0240
#define MCT_G_WSTAT       0x024C

#define MCT_G_TCON_START  BIT8
#define MCT_G_WSTAT_TCON  BIT16

STATIC
VOID
MctEnsureStarted (
  VOID
  )
{
  UINTN   Base;
  UINT32  Tcon;
  UINT32  Tries;

  Base = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  Tcon = MmioRead32 (Base + MCT_G_TCON);
  if ((Tcon & MCT_G_TCON_START) != 0) {
    return;
  }

  MmioWrite32 (Base + MCT_G_TCON, Tcon | MCT_G_TCON_START);
  for (Tries = 0x10000; Tries != 0; Tries--) {
    if ((MmioRead32 (Base + MCT_G_WSTAT) & MCT_G_WSTAT_TCON) != 0) {
      MmioWrite32 (Base + MCT_G_WSTAT, MCT_G_WSTAT_TCON);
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
  UINTN   Base;
  UINT32  Hi;
  UINT32  Hi2;
  UINT32  Lo;

  Base = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  Hi2  = MmioRead32 (Base + MCT_G_CNT_U);
  do {
    Hi  = Hi2;
    Lo  = MmioRead32 (Base + MCT_G_CNT_L);
    Hi2 = MmioRead32 (Base + MCT_G_CNT_U);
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
