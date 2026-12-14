/** @file
  ArmPlatformLib implementation for Samsung Galaxy Tab S 10.5 LTE
  (SM-T805Y / chagalllte / Exynos 5420).

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/ArmLib.h>
#include <Library/ArmPlatformLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Ppi/ArmMpCoreInfo.h>
#include <ExynosLogRing.h>

//
// Exynos 5420 Multi-Core Timer (MCT) global registers (base 0x101C0000)
// The Cortex-A15 ARMv7 Architected Generic Timer counter (CNTPCT/CNTVCT)
// is directly clocked by the 24 MHz MCT global free-running counter.
//
#define EXYNOS5420_MCT_G_TCON_OFFSET   0x0240
#define EXYNOS5420_MCT_G_WSTAT_OFFSET  0x024C
#define MCT_G_TCON_START               BIT8
#define MCT_G_WSTAT_TCON               BIT16

//
// Exynos 5420 Hardware Watchdog (s3c2410-wdt @ 0x101D0000, inside CMU/PMU/MCT region)
// S-Boot may leave WTCON active (sec_watchdog.sec_pet=5); disable early to avoid
// spontaneous resets during UEFI boot/shell.
//
#define EXYNOS5420_WDT_BASE            0x101D0000
#define EXYNOS5420_WTCON_OFFSET        0x0000
#define S3C2410_WTCON_RSTEN            BIT0
#define S3C2410_WTCON_INTEN            BIT2
#define S3C2410_WTCON_ENABLE           BIT5

//
// Exynos 5420 FIMD1 (0x14400000) hardware TE trigger for SM-T805Y S6TNMR7 AMOLED
// (CONFIG_FB_HW_TRIGGER=y in lineageos_chagalllte_defconfig, s3c-fb.c):
// S-Boot draws the splash once and masks HWTRGMASK_I80_RGB (BIT4) in TRIGCON
// (+0x201A4), freezing the panel GRAM on the Samsung logo. Setting BIT31|BIT4|BIT3
// and ensuring VIDCON0 ENVID|ENVID_F enables continuous 60 Hz TE frame updates.
//
#define EXYNOS5420_FIMD1_BASE          0x14400000
#define FIMD1_VIDCON0_OFFSET           0x0000
#define FIMD1_TRIGCON_OFFSET           0x201A4
#define FIMD1_VIDCON0_ENVID            BIT1
#define FIMD1_VIDCON0_ENVID_F          BIT0
#define FIMD1_TRIGCON_HWTRIGEN_PER_RGB BIT31
#define FIMD1_TRIGCON_HWTRGMASK        BIT4
#define FIMD1_TRIGCON_HWTRGEN          BIT3
#define FIMD1_TRIGCON_SW_MASK          (BIT1 | BIT0)

STATIC ARM_CORE_INFO mChagalllteMpCoreInfoTable[] = {
  {
    0x0,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (UINT64)0xFFFFFFFF
  },
  {
    0x1,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (UINT64)0xFFFFFFFF
  },
  {
    0x2,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (UINT64)0xFFFFFFFF
  },
  {
    0x3,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (EFI_PHYSICAL_ADDRESS)0x02020000,
    (UINT64)0xFFFFFFFF
  }
};

/**
  Return the current Boot Mode.
**/
EFI_BOOT_MODE
ArmPlatformGetBootMode (
  VOID
  )
{
  return BOOT_WITH_FULL_CONFIGURATION;
}

/**
  Ensure the Exynos 5420 MCT global free-running counter is running so the
  Cortex-A15 ARMv7 Architected Generic Timer ticks at 24 MHz.
**/
STATIC
VOID
Exynos5420EnsureMctGlobalCounterRunning (
  VOID
  )
{
  UINTN   MctBase;
  UINT32  Reg;
  UINT32  Timeout;

  MctBase = FixedPcdGet32 (PcdMctBaseAddress);
  Reg     = MmioRead32 (MctBase + EXYNOS5420_MCT_G_TCON_OFFSET);

  if ((Reg & MCT_G_TCON_START) == 0) {
    MmioWrite32 (MctBase + EXYNOS5420_MCT_G_TCON_OFFSET, Reg | MCT_G_TCON_START);
    for (Timeout = 0; Timeout < 0x10000; Timeout++) {
      if ((MmioRead32 (MctBase + EXYNOS5420_MCT_G_WSTAT_OFFSET) & MCT_G_WSTAT_TCON) != 0) {
        MmioWrite32 (MctBase + EXYNOS5420_MCT_G_WSTAT_OFFSET, MCT_G_WSTAT_TCON);
        break;
      }
    }
  }
}

/**
  Disable the Exynos 5420 s3c2410-wdt hardware watchdog if S-Boot left it active.
**/
STATIC
VOID
Exynos5420DisableWatchdog (
  VOID
  )
{
  UINT32  Wtcon;

  Wtcon  = MmioRead32 (EXYNOS5420_WDT_BASE + EXYNOS5420_WTCON_OFFSET);
  Wtcon &= ~(S3C2410_WTCON_ENABLE | S3C2410_WTCON_INTEN | S3C2410_WTCON_RSTEN);
  MmioWrite32 (EXYNOS5420_WDT_BASE + EXYNOS5420_WTCON_OFFSET, Wtcon);
}

/**
  Unmask FIMD1 hardware TE trigger so writes to 0x67000000 refresh on the
  SM-T805Y S6TNMR7 Super AMOLED panel (CONFIG_FB_HW_TRIGGER=y).
**/
STATIC
VOID
Exynos5420EnableFimdHwTrigger (
  VOID
  )
{
  UINT32  Trig;
  UINT32  Vidcon0;

  Trig  = MmioRead32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET);
  Trig &= ~FIMD1_TRIGCON_SW_MASK;
  Trig |= FIMD1_TRIGCON_HWTRIGEN_PER_RGB | FIMD1_TRIGCON_HWTRGMASK | FIMD1_TRIGCON_HWTRGEN;
  MmioWrite32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET, Trig);

  Vidcon0 = MmioRead32 (EXYNOS5420_FIMD1_BASE + FIMD1_VIDCON0_OFFSET);
  MmioWrite32 (
    EXYNOS5420_FIMD1_BASE + FIMD1_VIDCON0_OFFSET,
    Vidcon0 | FIMD1_VIDCON0_ENVID | FIMD1_VIDCON0_ENVID_F
    );
}

/**
  Initialize controllers that must be set up in the normal world.
  S-Boot already initialized DRAM, PLLs, FIMD1, UART2, GPIOs, and DWMMC rails;
  only disable the hardware watchdog, unmask FIMD1 TE refresh, and verify MCT.
**/
RETURN_STATUS
ArmPlatformInitialize (
  IN  UINTN  MpId
  )
{
  if (ArmPlatformIsPrimaryCore (MpId)) {
    // v6L (R2 Codex) : mode de demarrage tel que laisse par S-Boot, AVANT toute
    // ecriture de notre part (INFORM3 est reecrit juste en dessous).
    UINT32  EarlyRst = MmioRead32 (0x10040404U);
    UINT32  EarlyInf2 = MmioRead32 (0x10040808U);
    UINT32  EarlyInf3 = MmioRead32 (0x1004080CU);
    UINT32  EarlyGpx0 = MmioRead32 (0x13400C04U);
    //
    // v6L : conserve les 128 premiers Kio du log du demarrage PRECEDENT dans les
    // 128 derniers Kio de l anneau (0x40FE0000) avant de le remettre a zero, pour
    // diagnostiquer un demarrage rate (ecran noir) depuis le demarrage suivant.
    //
    {
      volatile UINT32  *Src = (volatile UINT32 *)(UINTN)LOG_RING_BASE;
      volatile UINT32  *Dst = (volatile UINT32 *)(UINTN)(LOG_RING_BASE + LOG_RING_SIZE - 0x20000U);
      UINTN            I;
      if (LOG_RING->Magic == LOG_RING_MAGIC) {
        for (I = 0; I < 0x20000U / 4U; I++) {
          Dst[I] = Src[I];
        }
        Dst[0] = 0x56455250U;  // PREV
      }
    }
    LogRingReset ();
    DEBUG ((DEBUG_INFO, "BOOTDIAG early: RST_STAT=0x%08x INFORM2=0x%08x INFORM3=0x%08x GPX0DAT=0x%08x\n",
            EarlyRst, EarlyInf2, EarlyInf3, EarlyGpx0));
    Exynos5420DisableWatchdog ();
    Exynos5420EnsureMctGlobalCounterRunning ();
    Exynos5420EnableFimdHwTrigger ();

    //
    // Clear the Samsung warm-reboot mode flag (PMU INFORM3, see kernel
    // sec-reboot.c: 0x12345670 | mode, mode 4 = RECOVERY). S-Boot has
    // already consumed it to select the boot partition; leaving it set
    // would make every further warm reset boot the recovery partition
    // (ours), trapping the device away from Android (BOOT p9).
    //
    MmioWrite32 (0x1004080CU, 0x12345670U);
  }

  return RETURN_SUCCESS;
}

/**
  Initialize system memory (no-op: DRAM is already initialized by S-Boot).
**/
VOID
ArmPlatformInitializeSystemMemory (
  VOID
  )
{
  // DRAM (0x20000000 - 0xDF9FFFFF) is pre-initialized by Samsung S-Boot.
}

EFI_STATUS
PrePeiCoreGetMpCoreInfo (
  OUT UINTN          *CoreCount,
  OUT ARM_CORE_INFO  **ArmCoreTable
  )
{
  *CoreCount    = sizeof (mChagalllteMpCoreInfoTable) / sizeof (ARM_CORE_INFO);
  *ArmCoreTable = mChagalllteMpCoreInfoTable;
  return EFI_SUCCESS;
}

STATIC ARM_MP_CORE_INFO_PPI  mMpCoreInfoPpi = {
  PrePeiCoreGetMpCoreInfo
};

STATIC EFI_PEI_PPI_DESCRIPTOR  mPlatformPpiTable[] = {
  {
    EFI_PEI_PPI_DESCRIPTOR_PPI,
    &gArmMpCoreInfoPpiGuid,
    &mMpCoreInfoPpi
  }
};

VOID
ArmPlatformGetPlatformPpiList (
  OUT UINTN                   *PpiListSize,
  OUT EFI_PEI_PPI_DESCRIPTOR  **PpiList
  )
{
  *PpiListSize = sizeof (mPlatformPpiTable);
  *PpiList     = mPlatformPpiTable;
}
