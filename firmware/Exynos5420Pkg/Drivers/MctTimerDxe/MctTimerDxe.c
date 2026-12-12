/** @file
  EFI_TIMER_ARCH_PROTOCOL driver backed by Exynos 5420 Multi-Core Timer (MCT)
  Global Comparator 0 (0x101C0000, 24 MHz).

  Verified interrupt routing on SM-T805Y (/proc/interrupts: 443 combiner mct_comp_irq):
    MCT G_COMP0 -> Interrupt Combiner (0x10440000) Group 23 Bit 3 -> GIC SPI 23 (INTID 55).

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/HardwareInterrupt.h>
#include <Protocol/Timer.h>

// Exynos 5420 MCT registers
#define MCT_G_CNT_L              0x0100
#define MCT_G_CNT_U              0x0104
#define MCT_G_COMP0_L            0x0200
#define MCT_G_COMP0_U            0x0204
#define MCT_G_TCON               0x0240
#define MCT_G_INT_CSTAT          0x0244
#define MCT_G_INT_ENB            0x0248
#define MCT_G_WSTAT              0x024C

#define MCT_G_TCON_COMP0_ENABLE  BIT0
#define MCT_G_TCON_COMP0_AUTOINC BIT1
#define MCT_G_TCON_START         BIT8

#define MCT_G_WSTAT_COMP0_L      BIT0
#define MCT_G_WSTAT_COMP0_U      BIT1
#define MCT_G_WSTAT_TCON         BIT16

// Exynos 5420 Interrupt Combiner (0x10440000, inside CMU/PMU/MCT MMIO map)
#define EXYNOS5_COMBINER_BASE    0x10440000
#define COMBINER_ENABLE_SET      0x00
#define COMBINER_ENABLE_CLEAR    0x04
#define MCT_G0_COMBINER_GROUP    23
#define MCT_G0_COMBINER_BIT      3
#define COMBINER_REG(Grp, Off)   (EXYNOS5_COMBINER_BASE + (((Grp) >> 2) * 0x10) + (Off))
#define COMBINER_SHIFT(Grp)      (((Grp) & 3) * 8)

STATIC EFI_HARDWARE_INTERRUPT_PROTOCOL  *mInterrupt           = NULL;
STATIC EFI_TIMER_NOTIFY                 mTimerNotifyFunction  = NULL;
STATIC UINT64                           mTimerPeriod          = 0;
STATIC UINT64                           mTimerTicks           = 0;
STATIC UINT64                           mTimerCompare         = 0;
STATIC UINT64                           mElapsedPeriods       = 1;
STATIC UINT32                           mIrqCount             = 0;

STATIC
VOID
MctWrite (
  IN UINT32  Offset,
  IN UINT32  Value,
  IN UINT32  WstatBit
  )
{
  UINTN   Base;
  UINT32  Tries;

  Base = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  MmioWrite32 (Base + Offset, Value);

  for (Tries = 0x10000; Tries != 0; Tries--) {
    if ((MmioRead32 (Base + MCT_G_WSTAT) & WstatBit) != 0) {
      MmioWrite32 (Base + MCT_G_WSTAT, WstatBit);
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

STATIC
VOID
MctComparatorStop (
  VOID
  )
{
  UINTN   Base;
  UINT32  Tcon;

  Base  = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  Tcon  = MmioRead32 (Base + MCT_G_TCON);
  Tcon &= ~(MCT_G_TCON_COMP0_ENABLE | MCT_G_TCON_COMP0_AUTOINC);
  MctWrite (MCT_G_TCON, Tcon, MCT_G_WSTAT_TCON);
  MmioWrite32 (Base + MCT_G_INT_ENB, 0);
}

STATIC
VOID
MctComparatorArm (
  IN UINT64  TicksFromNow
  )
{
  UINTN   Base;
  UINT64  Compare;
  UINT32  Tcon;

  Base          = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  Compare       = MctReadCounter () + TicksFromNow;
  mTimerCompare = Compare;

  MctWrite (MCT_G_COMP0_L, (UINT32)Compare, MCT_G_WSTAT_COMP0_L);
  MctWrite (MCT_G_COMP0_U, (UINT32)RShiftU64 (Compare, 32), MCT_G_WSTAT_COMP0_U);

  MmioWrite32 (Base + MCT_G_INT_ENB, 1);

  Tcon = MmioRead32 (Base + MCT_G_TCON);
  MctWrite (MCT_G_TCON, Tcon | MCT_G_TCON_START | MCT_G_TCON_COMP0_ENABLE, MCT_G_WSTAT_TCON);
}

EFI_STATUS
EFIAPI
MctTimerRegisterHandler (
  IN EFI_TIMER_ARCH_PROTOCOL  *This,
  IN EFI_TIMER_NOTIFY         NotifyFunction
  )
{
  if ((NotifyFunction == NULL) && (mTimerNotifyFunction == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((NotifyFunction != NULL) && (mTimerNotifyFunction != NULL)) {
    return EFI_ALREADY_STARTED;
  }

  mTimerNotifyFunction = NotifyFunction;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MctTimerSetTimerPeriod (
  IN EFI_TIMER_ARCH_PROTOCOL  *This,
  IN UINT64                   TimerPeriod
  )
{
  EFI_TPL  OldTpl;

  MctComparatorStop ();

  if (TimerPeriod != 0) {
    mTimerTicks = DivU64x32 (
                    MultU64x32 (TimerPeriod, FixedPcdGet32 (PcdMctFrequencyHz)),
                    10000000U
                    );
    if (mTimerTicks == 0) {
      mTimerTicks = 1;
    }

    OldTpl          = gBS->RaiseTPL (TPL_HIGH_LEVEL);
    mTimerPeriod    = TimerPeriod;
    mElapsedPeriods = 1;
    gBS->RestoreTPL (OldTpl);

    MctComparatorArm (mTimerTicks);
  } else {
    OldTpl          = gBS->RaiseTPL (TPL_HIGH_LEVEL);
    mTimerPeriod    = 0;
    mElapsedPeriods = 1;
    gBS->RestoreTPL (OldTpl);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MctTimerGetTimerPeriod (
  IN  EFI_TIMER_ARCH_PROTOCOL  *This,
  OUT UINT64                   *TimerPeriod
  )
{
  if (TimerPeriod == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *TimerPeriod = mTimerPeriod;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MctTimerGenerateSoftInterrupt (
  IN EFI_TIMER_ARCH_PROTOCOL  *This
  )
{
  return EFI_UNSUPPORTED;
}

STATIC EFI_TIMER_ARCH_PROTOCOL  mMctTimerProtocol = {
  MctTimerRegisterHandler,
  MctTimerSetTimerPeriod,
  MctTimerGetTimerPeriod,
  MctTimerGenerateSoftInterrupt
};

STATIC
VOID
EFIAPI
MctTimerInterruptHandler (
  IN HARDWARE_INTERRUPT_SOURCE  Source,
  IN EFI_SYSTEM_CONTEXT         SystemContext
  )
{
  EFI_TPL  OldTpl;
  UINTN    Base;
  UINT64   Now;

  OldTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);

  // Clear MCT CSTAT twice BEFORE GIC EOI so level-triggered SPI 23 drops cleanly
  Base = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  MmioWrite32 (Base + MCT_G_INT_CSTAT, 1);
  MmioWrite32 (Base + MCT_G_INT_CSTAT, 1);
  mInterrupt->EndOfInterrupt (mInterrupt, Source);

  if (mTimerNotifyFunction != NULL) {
    mIrqCount++;
    if ((mIrqCount == 1) || (mIrqCount == 1000)) {
      DEBUG ((DEBUG_INFO, "MctTimerDxe: tick #%u\n", mIrqCount));
    }

    Now = MctReadCounter ();
    if ((Now > mTimerCompare) && (mTimerTicks != 0)) {
      mElapsedPeriods = DivU64x32 (Now - mTimerCompare, (UINT32)mTimerTicks) + 1;
    } else {
      mElapsedPeriods = 1;
    }

    MctComparatorArm (mTimerTicks);
    mTimerNotifyFunction (MultU64x32 (mTimerPeriod, (UINT32)mElapsedPeriods));
  }

  gBS->RestoreTPL (OldTpl);
}


//
// v4d (fork klimt) : marqueurs bruts dans le journal 0x9E000000 (layout
// DiagJournal.h). Aucune allocation, aucun boot service.
//
#define MCT_TRACE_MAGIC_HDR  0x314A5244u
#define MCT_TRACE_MAGIC_REC  0x31434552u
#define MCT_TRACE_MAX_REC   16362u   /* ring borne a 0x7FE00 */

STATIC
VOID
MctEbsTrace (
  IN UINT32  Type
  )
{
  UINT32  N;
  UINT32  R;
  UINT32  Slot;
  UINT32  Hb;
  UINT32  BootSeq;

  /* Acces via IoLib : volatile + barrieres memoire ARM du filtre Io. */
  if (MmioRead32 (0x9E000000u) != MCT_TRACE_MAGIC_HDR) {
    return;
  }

  BootSeq = MmioRead32 (0x9E000004u);
  Hb      = MmioRead32 (0x9E00000Cu);

  /* 1) slot FIXE (bloc de phases 0x9E07FF00) */
  Slot = Type - 0x20u;
  if (Slot <= 8u) {
    /* bloc de phases 0x9E07FE00 : slot 32 o = primaire + inversee */
    R = 0x9E07FE00u + 0x10u + (Slot * 32u);
    MmioWrite32 (0x9E07FE00u, 0x48504A44u);
    MmioWrite32 (0x9E07FE04u, BootSeq);
    MmioWrite32 (0x9E07FE08u, ~0x48504A44u);
    MmioWrite32 (0x9E07FE0Cu, ~BootSeq);
    MmioWrite32 (R + 0x00u, Type);
    MmioWrite32 (R + 0x04u, 0);
    MmioWrite32 (R + 0x08u, Hb);
    MmioWrite32 (R + 0x0Cu, MmioRead32 (0x9E000008u));
    MmioWrite32 (R + 0x10u, ~Type);
    MmioWrite32 (R + 0x14u, 0xFFFFFFFFu);
    MmioWrite32 (R + 0x18u, ~Hb);
    MmioWrite32 (R + 0x1Cu, ~MmioRead32 (0x9E000008u));
  }

  /* 2) ring (best effort) */
  N = MmioRead32 (0x9E000008u);
  if (N < MCT_TRACE_MAX_REC) {
    R = 0x9E000000u + 64u + (N * 32u);
    MmioWrite32 (R + 0x00u, MCT_TRACE_MAGIC_REC);
    MmioWrite32 (R + 0x04u, N + 1u);
    MmioWrite32 (R + 0x08u, BootSeq);
    MmioWrite32 (R + 0x0Cu, Hb);
    MmioWrite32 (R + 0x10u, Type);
    MmioWrite32 (R + 0x14u, 0);
    MmioWrite32 (R + 0x18u, 0);
    MmioWrite32 (R + 0x1Cu, 0);
    MmioWrite32 (0x9E000008u, N + 1u);
  }

  __asm__ volatile ("dsb 0xF" ::: "memory");
}

STATIC
VOID
EFIAPI
MctTimerExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  MctEbsTrace (0x27);  /* entree callback EBS MctTimerDxe */
  MctComparatorStop ();
  MctEbsTrace (0x28);  /* sortie callback EBS MctTimerDxe */
}

EFI_STATUS
EFIAPI
MctTimerDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   ExitEvent;
  UINT32      Irq;
  UINTN       Base;
  UINT32      Tcon;

  Status = gBS->LocateProtocol (
                  &gHardwareInterruptProtocolGuid,
                  NULL,
                  (VOID **)&mInterrupt
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Mask all other sources in Combiner group 23 and unmask bit 3 (MCT G_COMP0)
  MmioWrite32 (
    COMBINER_REG (MCT_G0_COMBINER_GROUP, COMBINER_ENABLE_CLEAR),
    0xFFU << COMBINER_SHIFT (MCT_G0_COMBINER_GROUP)
    );
  MmioWrite32 (
    COMBINER_REG (MCT_G0_COMBINER_GROUP, COMBINER_ENABLE_SET),
    1U << (COMBINER_SHIFT (MCT_G0_COMBINER_GROUP) + MCT_G0_COMBINER_BIT)
    );

  // Ensure MCT free-running global counter is started and comparator is stopped
  Base = (UINTN)FixedPcdGet32 (PcdMctBaseAddress);
  Tcon = MmioRead32 (Base + MCT_G_TCON);
  if ((Tcon & MCT_G_TCON_START) == 0) {
    MctWrite (MCT_G_TCON, Tcon | MCT_G_TCON_START, MCT_G_WSTAT_TCON);
  }

  MctComparatorStop ();
  MmioWrite32 (Base + MCT_G_INT_CSTAT, 1);
  MmioWrite32 (Base + MCT_G_INT_CSTAT, 1);

  Irq    = FixedPcdGet32 (PcdMctGlobalTimerIrq);
  Status = mInterrupt->RegisterInterruptSource (mInterrupt, Irq, MctTimerInterruptHandler);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = mInterrupt->EnableInterruptSource (mInterrupt, Irq);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &ImageHandle,
                  &gEfiTimerArchProtocolGuid,
                  &mMctTimerProtocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  gBS->CreateEventEx (
         EVT_NOTIFY_SIGNAL,
         TPL_NOTIFY,
         MctTimerExitBootServices,
         NULL,
         &gEfiEventExitBootServicesGuid,
         &ExitEvent
         );

  // Default 1 ms DXE system tick (10,000 * 100 ns)
  Status = MctTimerSetTimerPeriod (&mMctTimerProtocol, 10000);
  DEBUG ((DEBUG_INFO, "MctTimerDxe: Armed MCT G_COMP0 on GIC INTID %u (%r)\n", Irq, Status));
  return Status;
}
