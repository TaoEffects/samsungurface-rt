/** @file
  SMP Secondary Core Parking & Dynamic ACPI 6.0 MADT Publisher for Exynos 5420
  (Samsung Galaxy Tab S 10.5 LTE / SM-T805Y, ARM32 Cortex-A15).

  Brings cores 1..3 of the active Cortex-A15 cluster out of reset via PMU
  ARM_CORE_CONFIGURATION(n) + SYSRAM_NS boot vector (0x0207301C), parks them
  in 4 KiB ARM ACPI Parking Protocol v1 mailboxes, and dynamically installs
  the MADT (APIC) listing CPU0 plus every secondary core that parked cleanly.
  If secondary bring-up fails on any core, Windows still receives a valid
  MADT containing all active parked cores (at minimum CPU0).

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <IndustryStandard/Acpi60.h>
#include <Library/AcpiLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/AcpiTable.h>

#include "../../AcpiTables/AcpiTables.h"

#define MAX_CORES           4

#define SYSRAM_NS           0x02073000U
#define SYSRAM_BOOT_VECTOR  (SYSRAM_NS + 0x1CU)
#define SYSRAM_CPU_STATE(n) (SYSRAM_NS + 0x28U + (n) * 4U)

#define PMU_CORE_CONFIG(n)  (0x10042000U + (n) * 0x80U)
#define PMU_CORE_STATUS(n)  (PMU_CORE_CONFIG (n) + 4U)
#define CORE_LOCAL_PWR_EN   0x3U

#define MB_SIZE             SIZE_4KB
#define MB_PROCESSOR_ID     0x000U
#define MB_JUMP_ADDRESS     0x008U
#define FW_STATE            0x800U
#define FW_GIC_ID           0x804U
#define FW_ACTLR            0x808U
#define FW_CPSR             0x80CU
#define FW_MPIDR            0x810U
#define FW_SCTLR            0x814U
#define FW_STATE_PARKED     1U

// Diagnostic switch: when 0, the MADT is published with only the boot CPU, so
// Windows never attempts AP startup at all, while the secondaries are still
// brought up and parked (the recovery chord in Park.S keeps working).  This
// isolates "15035 dies during KeStartAllProcessors" from "15035 dies in Mm
// earlier"; set back to 1 to restore 4-core operation.
// v5A (13/12, arbitrage Claude+ChatGPT) : mono-GICC par defaut — retire la
// variable SMP du premier demarrage NT. Les coeurs 1-3 restent parques dans
// Park.S (corde VolUp+VolDown active), simplement non annonces au noyau.
#define PUBLISH_PARKED_CPUS 1

// Recovery chord, polled from the park loop (Park.S): VolUp + VolDown are
// GPX0_2/GPX0_3, active low on GPX0DAT.  Unlike the halextmct chord this one
// stays alive after the kernel bugchecks and halts, and the SWRESET it raises
// is a PMU warm reset that keeps DRAM refreshing, so the persistent log rings
// survive it without a single lost bit.
#define CHAGALLLTE_GPIO_GPX0_DAT   0x13400C04U
#define CHAGALLLTE_PMU_SWRESET     0x10040400U
#define CHORD_HOLD_ITERATIONS      30U       // ~2-4 s at the observed ~10-15 polls/s
#define PARK_DELAY_ITERATIONS      0x40000U  // uncached-fetch pace: ~50-100 ms per pass

extern UINT8  MpParkStart[];
extern UINT8  MpParkLiterals[];
extern UINT8  MpParkEnd[];

#pragma pack (1)
typedef struct {
  EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER  Header;
  EFI_ACPI_6_0_GIC_STRUCTURE                           Gicc[MAX_CORES];
  EFI_ACPI_6_0_GIC_DISTRIBUTOR_STRUCTURE               Gicd;
} EXYNOS5420_DYNAMIC_MADT;
#pragma pack ()

STATIC
UINT32
MbRead (
  IN UINTN  Mailbox,
  IN UINTN  Offset
  )
{
  InvalidateDataCacheRange ((VOID *)(Mailbox + Offset), sizeof (UINT32));
  return MmioRead32 (Mailbox + Offset);
}

STATIC
BOOLEAN
StartCore (
  IN UINTN  Core,
  IN UINTN  PmuIndex,
  IN UINTN  Mailbox
  )
{
  UINTN  Retry;

  DEBUG ((
    DEBUG_INFO,
    "MpParkDxe: core %u: pmu %u status 0x%x, sysram cpu state 0x%x\n",
    Core,
    PmuIndex,
    MmioRead32 (PMU_CORE_STATUS (PmuIndex)),
    MmioRead32 (SYSRAM_CPU_STATE (Core))
    ));

  if ((MmioRead32 (PMU_CORE_STATUS (PmuIndex)) & CORE_LOCAL_PWR_EN) == 0) {
    MmioWrite32 (PMU_CORE_CONFIG (PmuIndex), CORE_LOCAL_PWR_EN);
    for (Retry = 0; (MmioRead32 (PMU_CORE_STATUS (PmuIndex)) & CORE_LOCAL_PWR_EN) != CORE_LOCAL_PWR_EN; Retry++) {
      if (Retry > 100) {
        DEBUG ((
          DEBUG_ERROR,
          "MpParkDxe: core %u power-up timed out (status 0x%x)\n",
          Core,
          MmioRead32 (PMU_CORE_STATUS (PmuIndex))
          ));
        return FALSE;
      }

      gBS->Stall (100);
    }
  }

  for (Retry = 0; Retry < 1000; Retry++) {
    ArmDataSynchronizationBarrier ();
    __asm__ volatile ("sev" ::: "memory");
    if (MbRead (Mailbox, FW_STATE) == FW_STATE_PARKED) {
      DEBUG ((
        DEBUG_INFO,
        "MpParkDxe: core %u parked after %u us: MPIDR=0x%08x GIC=%u CPSR=0x%x SCTLR=0x%08x ACTLR=0x%08x\n",
        Core,
        Retry * 100,
        MbRead (Mailbox, FW_MPIDR),
        MbRead (Mailbox, FW_GIC_ID),
        MbRead (Mailbox, FW_CPSR),
        MbRead (Mailbox, FW_SCTLR),
        MbRead (Mailbox, FW_ACTLR)
        ));
      return TRUE;
    }

    gBS->Stall (100);
  }

  DEBUG ((
    DEBUG_ERROR,
    "MpParkDxe: core %u did not reach parking loop (pmu 0x%x, sysram state 0x%x)\n",
    Core,
    MmioRead32 (PMU_CORE_STATUS (PmuIndex)),
    MmioRead32 (SYSRAM_CPU_STATE (Core))
    ));
  return FALSE;
}

STATIC
VOID
SetGicc (
  OUT EFI_ACPI_6_0_GIC_STRUCTURE  *Gicc,
  IN  UINT32                      GicId,
  IN  UINT64                      BootMpidr,
  IN  UINTN                       Core,
  IN  UINTN                       MailboxBase
  )
{
  UINT32                      GiccBase;
  EFI_ACPI_6_0_GIC_STRUCTURE  Init;

  GiccBase = FixedPcdGet32 (PcdGicInterruptInterfaceBase);
  ZeroMem (&Init, sizeof (Init));

  Init.Type               = EFI_ACPI_6_0_GIC;
  Init.Length             = sizeof (EFI_ACPI_6_0_GIC_STRUCTURE);
  Init.Reserved           = EFI_ACPI_RESERVED_WORD;
  Init.CPUInterfaceNumber = GicId;
  Init.AcpiProcessorUid   = GicId;
  Init.Flags              = EFI_ACPI_6_0_GIC_ENABLED;
  Init.PhysicalBaseAddress = (UINT64)GiccBase;
  Init.MPIDR              = (BootMpidr & 0xFF00ULL) | (UINT64)Core;

  if (MailboxBase != 0) {
    Init.ParkingProtocolVersion = 1;
    Init.ParkedAddress          = (UINT64)(MailboxBase + Core * MB_SIZE);
  } else {
    Init.ParkingProtocolVersion = 1;
    Init.ParkedAddress          = EXYNOS5420_PARK_MAILBOX_BASE + (UINT64)(Core * MB_SIZE);
  }

  CopyMem (Gicc, &Init, sizeof (Init));
}

STATIC
EFI_STATUS
InstallMadt (
  IN UINT64   Mpidr,
  IN UINT32   BootGicId,
  IN UINTN    MailboxBase,
  IN BOOLEAN  *Parked
  )
{
  EFI_ACPI_TABLE_PROTOCOL  *AcpiTable;
  EXYNOS5420_DYNAMIC_MADT  Madt;
  UINTN                    Core;
  UINTN                    Count;
  UINTN                    TableKey;
  EFI_STATUS               Status;
  UINT32                   GiccBase;
  UINT32                   GicdBase;
  STATIC CONST UINT8       OemId[6] = { EXYNOS5420_ACPI_OEM_ID };

  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  GiccBase = FixedPcdGet32 (PcdGicInterruptInterfaceBase);
  GicdBase = FixedPcdGet32 (PcdGicDistributorBase);

  ZeroMem (&Madt, sizeof (Madt));
  Madt.Header.Header.Signature       = EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE;
  Madt.Header.Header.Revision        = EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_REVISION;
  CopyMem (Madt.Header.Header.OemId, OemId, sizeof (Madt.Header.Header.OemId));
  Madt.Header.Header.OemTableId      = EXYNOS5420_ACPI_OEM_TABLE_ID;
  Madt.Header.Header.OemRevision     = EXYNOS5420_ACPI_OEM_REVISION;
  Madt.Header.Header.CreatorId       = EXYNOS5420_ACPI_CREATOR_ID;
  Madt.Header.Header.CreatorRevision = EXYNOS5420_ACPI_CREATOR_REVISION;
  Madt.Header.LocalApicAddress       = GiccBase;
  Madt.Header.Flags                  = 0;

  // Boot CPU first, then each successfully parked secondary core
  Count = 0;
  SetGicc (&Madt.Gicc[Count++], BootGicId, Mpidr, (UINTN)(Mpidr & 0x3ULL), MailboxBase);
#if PUBLISH_PARKED_CPUS
  for (Core = 0; Core < MAX_CORES; Core++) {
    if (Parked[Core]) {
      SetGicc (
        &Madt.Gicc[Count++],
        MbRead (MailboxBase + Core * MB_SIZE, FW_GIC_ID),
        Mpidr,
        Core,
        MailboxBase
        );
    }
  }
#else
  (VOID)Parked;
  (VOID)Core;
#endif

  // Place GICD immediately after the final GICC entry
  {
    EFI_ACPI_6_0_GIC_DISTRIBUTOR_STRUCTURE  Gicd =
      EFI_ACPI_6_0_GIC_DISTRIBUTOR_INIT (0, GicdBase, 0, EFI_ACPI_6_0_GIC_V2);
    CopyMem (&Madt.Gicc[Count], &Gicd, sizeof (Gicd));
  }

  Madt.Header.Header.Length = (UINT32)(
    sizeof (Madt.Header) +
    Count * sizeof (EFI_ACPI_6_0_GIC_STRUCTURE) +
    sizeof (EFI_ACPI_6_0_GIC_DISTRIBUTOR_STRUCTURE)
    );

  DEBUG ((DEBUG_INFO, "MpParkDxe: Installing ACPI 6.0 MADT with %u CPU(s) (len=%u)\n", Count, Madt.Header.Header.Length));
  return AcpiTable->InstallAcpiTable (AcpiTable, &Madt, Madt.Header.Header.Length, &TableKey);
}

EFI_STATUS
EFIAPI
MpParkDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_PHYSICAL_ADDRESS  Pages;
  UINTN                 MailboxBase;
  UINTN                 Code;
  UINT64                Mpidr;
  UINTN                 BootCore;
  UINTN                 PmuOffset;
  UINT32                BootGicId;
  UINT32                GicdBase;
  UINT32                GiccBase;
  UINT32                TargetMask;
  UINT32                *Literals;
  BOOLEAN               Parked[MAX_CORES];
  UINTN                 Core;
  EFI_STATUS            Status;

  ZeroMem (Parked, sizeof (Parked));

  GicdBase   = FixedPcdGet32 (PcdGicDistributorBase);
  GiccBase   = FixedPcdGet32 (PcdGicInterruptInterfaceBase);
  Mpidr      = ArmReadMpidr ();
  BootCore   = (UINTN)(Mpidr & 0x3ULL);
  PmuOffset  = (((Mpidr >> 8) & 0xFULL) != 0) ? 4 : 0;
  TargetMask = MmioRead32 (GicdBase + 0x800U) & 0xFFU;
  BootGicId  = (TargetMask != 0) ? (UINT32)(31 - __builtin_clz (TargetMask)) : 0;

  DEBUG ((
    DEBUG_INFO,
    "MpParkDxe: boot CPU MPIDR=0x%08x (cluster %u core %u), GIC=%u, sysram boot_vec=0x%08x\n",
    (UINT32)Mpidr,
    (UINT32)((Mpidr >> 8) & 0xFULL),
    BootCore,
    BootGicId,
    MmioRead32 (SYSRAM_BOOT_VECTOR)
    ));

  // Log previous mailbox states before re-initializing (survives warm reset)
  for (Core = 1; Core < MAX_CORES; Core++) {
    UINTN  PrevMb = (UINTN)EXYNOS5420_PARK_MAILBOX_BASE + Core * MB_SIZE;
    DEBUG ((
      DEBUG_INFO,
      "MpParkDxe: prev core %u: procId=0x%08x jump=0x%08x state=%u jmpSeen=0x%08x\n",
      Core,
      MmioRead32 (PrevMb + MB_PROCESSOR_ID),
      MmioRead32 (PrevMb + MB_JUMP_ADDRESS),
      MmioRead32 (PrevMb + FW_STATE),
      MmioRead32 (PrevMb + 0x818U)
      ));
  }

  // Use dedicated uncached reserved region (0x9E080000: 1 code page + 4 mailbox pages)
  Code        = (UINTN)EXYNOS5420_PARK_CODE_BASE;
  MailboxBase = (UINTN)EXYNOS5420_PARK_MAILBOX_BASE;
  (VOID)Pages;
  (VOID)Status;
  ZeroMem ((VOID *)Code, SIZE_4KB * (1 + MAX_CORES));

  // Initialize ProcessorId = 0xFFFFFFFF in every mailbox per ARM Parking Protocol v1
  for (Core = 0; Core < MAX_CORES; Core++) {
    MmioWrite32 (MailboxBase + Core * MB_SIZE + MB_PROCESSOR_ID, 0xFFFFFFFFU);
  }

  CopyMem ((VOID *)Code, MpParkStart, (UINTN)(MpParkEnd - MpParkStart));
  Literals    = (UINT32 *)(Code + (UINTN)(MpParkLiterals - MpParkStart));
  Literals[0] = (UINT32)MailboxBase;
  Literals[1] = GiccBase;
  Literals[2] = GicdBase;
  Literals[3] = CHAGALLLTE_GPIO_GPX0_DAT;
  Literals[4] = CHAGALLLTE_PMU_SWRESET;
  Literals[5] = CHORD_HOLD_ITERATIONS;
  Literals[6] = PARK_DELAY_ITERATIONS;

  // Flush code + mailboxes to PoC so caches-off secondary cores see them
  WriteBackInvalidateDataCacheRange ((VOID *)Code, SIZE_4KB * (1 + MAX_CORES));
  InvalidateInstructionCacheRange ((VOID *)Code, SIZE_4KB);

  MmioWrite32 (SYSRAM_BOOT_VECTOR, (UINT32)Code);
  ArmDataSynchronizationBarrier ();

  for (Core = 0; Core < MAX_CORES; Core++) {
    if (Core == BootCore) {
      continue;
    }

    Parked[Core] = StartCore (Core, Core + PmuOffset, MailboxBase + Core * MB_SIZE);
  }

  return InstallMadt (Mpidr, BootGicId, MailboxBase, Parked);
}
