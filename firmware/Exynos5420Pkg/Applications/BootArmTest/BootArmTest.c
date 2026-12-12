/** @file
  ARM32 Windows RT / Windows 10 ARM32 Pre-Boot Diagnostic & Verification App
  (BootArmTest.efi / standalone BOOTARM.EFI) for Samsung Galaxy Tab S 10.5 LTE
  (SM-T805Y / chagalllte / Exynos 5420).

  Verifies live CPU identity (MIDR/MPIDR/CPSR), VFPv4 & NEON execution,
  ARM Generic Architected Timer (CNTFRQ/CNTPCT), Hardware-Reduced ACPI 5.1
  tables (RSDP/XSDT/FADT/MADT/GTDT/DSDT + MADT MPIDR match), GOP framebuffer,
  Synaptics Touch AbsolutePointer, and read-only FAT32 media readiness.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/Acpi.h>
#include <IndustryStandard/Acpi51.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>

STATIC
VOID
LogBoth (
  IN CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Buf[256];
  CHAR8    AsciiBuf[256];
  UINTN    Idx;

  VA_START (Marker, Format);
  UnicodeVSPrint (Buf, sizeof (Buf), Format, Marker);
  VA_END (Marker);

  Print (L"%s", Buf);

  for (Idx = 0; Idx < sizeof (AsciiBuf) - 1 && Buf[Idx] != L'\0'; Idx++) {
    AsciiBuf[Idx] = (Buf[Idx] < 0x80) ? (CHAR8)Buf[Idx] : '?';
  }
  AsciiBuf[Idx] = '\0';
  DEBUG ((DEBUG_INFO, "[BootArmTest] %a", AsciiBuf));
}

STATIC
UINT32
ReadMidr (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("mrc p15, 0, %0, c0, c0, 0" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ReadMpidr (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("mrc p15, 0, %0, c0, c0, 5" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ReadCpsr (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("mrs %0, cpsr" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ReadCpacr (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("mrc p15, 0, %0, c1, c0, 2" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ReadFpexc (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("vmrs %0, fpexc" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ReadCntfrq (
  VOID
  )
{
  UINT32  Val;
  __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (Val));
  return Val;
}

STATIC
UINT64
ReadCntpct (
  VOID
  )
{
  UINT32  Lo;
  UINT32  Hi;
  __asm__ volatile ("isb; mrrc p15, 0, %0, %1, c14" : "=r" (Lo), "=r" (Hi));
  return (((UINT64)Hi) << 32) | (UINT64)Lo;
}

STATIC
UINT32
TestNeonAdd (
  IN UINT32  A,
  IN UINT32  B
  )
{
  UINT32  Result;
  __asm__ volatile (
    "vdup.32 d0, %1\n\t"
    "vdup.32 d1, %2\n\t"
    "vadd.i32 d2, d0, d1\n\t"
    "vmov.32 %0, d2[0]\n\t"
    : "=r" (Result)
    : "r" (A), "r" (B)
    : "d0", "d1", "d2"
    );
  return Result;
}

STATIC
BOOLEAN
CheckAcpiChecksum (
  IN CONST VOID  *Buffer,
  IN UINTN       Length
  )
{
  return (CalculateSum8 ((CONST UINT8 *)Buffer, Length) == 0);
}

STATIC
VOID
SigToUnicode (
  IN  UINT32  Sig,
  OUT CHAR16  Out[5]
  )
{
  Out[0] = (CHAR16)(Sig & 0xFF);
  Out[1] = (CHAR16)((Sig >> 8) & 0xFF);
  Out[2] = (CHAR16)((Sig >> 16) & 0xFF);
  Out[3] = (CHAR16)((Sig >> 24) & 0xFF);
  Out[4] = L'\0';
}

STATIC
VOID
InspectMadt (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINT32                             LiveMpidrAff,
  OUT BOOLEAN                           *MpidrMatched
  )
{
  CONST UINT8  *Ptr;
  CONST UINT8  *End;
  UINT8        SubType;
  UINT8        SubLen;

  *MpidrMatched = FALSE;
  Ptr = ((CONST UINT8 *)Table) + sizeof (EFI_ACPI_5_1_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER);
  End = ((CONST UINT8 *)Table) + Table->Length;

  while (Ptr + 2 <= End) {
    SubType = Ptr[0];
    SubLen  = Ptr[1];
    if (SubLen < 2 || Ptr + SubLen > End) {
      break;
    }

    if (SubType == EFI_ACPI_5_1_GIC && SubLen >= sizeof (EFI_ACPI_5_1_GIC_STRUCTURE)) {
      CONST EFI_ACPI_5_1_GIC_STRUCTURE  *Gicc = (CONST EFI_ACPI_5_1_GIC_STRUCTURE *)Ptr;
      BOOLEAN                           Enabled = ((Gicc->Flags & EFI_ACPI_5_1_GIC_ENABLED) != 0);
      if (Enabled && ((UINT32)(Gicc->MPIDR & 0x00FFFFFFULL) == LiveMpidrAff)) {
        *MpidrMatched = TRUE;
      }
      LogBoth (
        L"    MADT GICC[%u] UID=%u MPIDR=0x%03lx Flags=0x%x (%s) GICC=0x%08lx\r\n",
        Gicc->CPUInterfaceNumber,
        Gicc->AcpiProcessorUid,
        (UINT64)Gicc->MPIDR,
        Gicc->Flags,
        Enabled ? L"ENABLED" : L"disabled",
        (UINT64)Gicc->PhysicalBaseAddress
        );
    } else if (SubType == EFI_ACPI_5_1_GICD && SubLen >= sizeof (EFI_ACPI_5_1_GIC_DISTRIBUTOR_STRUCTURE)) {
      CONST EFI_ACPI_5_1_GIC_DISTRIBUTOR_STRUCTURE  *Gicd = (CONST EFI_ACPI_5_1_GIC_DISTRIBUTOR_STRUCTURE *)Ptr;
      LogBoth (
        L"    MADT GICD ID=%u Base=0x%08lx SysVecBase=%u\r\n",
        Gicd->GicId,
        (UINT64)Gicd->PhysicalBaseAddress,
        Gicd->SystemVectorBase
        );
    }

    Ptr += SubLen;
  }
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32                                            Midr;
  UINT32                                            Mpidr;
  UINT32                                            Cpsr;
  UINT32                                            PartNum;
  UINT32                                            Cpacr;
  UINT32                                            Fpexc;
  UINT32                                            NeonRes;
  UINT32                                            Cntfrq;
  UINT64                                            Cntpct0;
  UINT64                                            Cntpct1;
  UINT64                                            Mct0;
  UINT64                                            Mct1;
  UINTN                                             Idx;
  EFI_ACPI_5_1_ROOT_SYSTEM_DESCRIPTION_POINTER      *Rsdp;
  BOOLEAN                                           AcpiOk;
  BOOLEAN                                           MpidrMatched;
  BOOLEAN                                           SawFadt;
  BOOLEAN                                           SawMadt;
  BOOLEAN                                           SawGtdt;
  BOOLEAN                                           SawDsdt;
  EFI_GRAPHICS_OUTPUT_PROTOCOL                      *Gop;
  EFI_ABSOLUTE_POINTER_PROTOCOL                     *Touch;
  EFI_HANDLE                                        *FsHandles;
  UINTN                                             FsCount;
  EFI_STATUS                                        Status;

  LogBoth (L"\r\n===================================================================\r\n");
  LogBoth (L" Exynos5420Pkg ARM32 Windows Readiness Diagnostic (BOOTARM.EFI)\r\n");
  LogBoth (L" Samsung Galaxy Tab S 10.5 LTE (SM-T805Y / chagalllte)\r\n");
  LogBoth (L"===================================================================\r\n");

  //
  // 1. CPU Identity & Execution Mode
  //
  Midr    = ReadMidr ();
  Mpidr   = ReadMpidr ();
  Cpsr    = ReadCpsr ();
  PartNum = (Midr >> 4) & 0xFFF;

  LogBoth (
    L"[CPU]   MIDR=0x%08x (%s) MPIDR=0x%08x (Aff1=%u Aff0=%u) CPSR=0x%08x (Mode=0x%02x)\r\n",
    Midr,
    (PartNum == 0xC0F) ? L"Cortex-A15" : ((PartNum == 0xC07) ? L"Cortex-A7" : L"ARMv7"),
    Mpidr,
    (Mpidr >> 8) & 0xFF,
    Mpidr & 0xFF,
    Cpsr,
    Cpsr & 0x1F
    );

  //
  // 2. VFPv4 / NEON Verification
  //
  Cpacr   = ReadCpacr ();
  Fpexc   = ReadFpexc ();
  NeonRes = TestNeonAdd (0x12345600, 0x00000078);
  LogBoth (
    L"[VFP]   CPACR=0x%08x (CP10/11=%s) FPEXC=0x%08x (EN=%u) NEON vadd=0x%08x (%s)\r\n",
    Cpacr,
    (((Cpacr >> 20) & 0xF) == 0xF) ? L"FULL" : L"RESTRICTED",
    Fpexc,
    (Fpexc >> 30) & 1,
    NeonRes,
    (NeonRes == 0x12345678) ? L"PASS" : L"FAIL"
    );

  //
  // 3. ARM Architected Generic Timer & Exynos MCT
  //
  Cntfrq  = ReadCntfrq ();
  if (Cntfrq == 0) {
    //
    // CNTFRQ is Secure-PL1 only: a direct NS write raises Undefined Instruction,
    // and SMC_CMD_REG(-101, SMC_REG_ID_CP15(14,0,0,0)) hangs Samsung's monitor
    // (both verified on SM-T805Y). Report only; do NOT retry either approach.
    //
    LogBoth (L"[TIMER] CNTFRQ=0 (S-Boot never programmed it; NS write UNDEFINED, SMC write hangs)\r\n");
  }
  Cntpct0 = ReadCntpct ();
  Mct0    = GetPerformanceCounter ();
  gBS->Stall (10000);
  Cntpct1 = ReadCntpct ();
  Mct1    = GetPerformanceCounter ();

  LogBoth (
    L"[TIMER] CNTFRQ=%u Hz | CNTPCT delta(10ms)=%lu (~%lu Hz) | MCT delta(10ms)=%lu\r\n",
    Cntfrq,
    Cntpct1 - Cntpct0,
    (Cntpct1 - Cntpct0) * 100ULL,
    Mct1 - Mct0
    );

  //
  // 4. ACPI 5.1 Table Audit
  //
  Rsdp         = NULL;
  AcpiOk       = FALSE;
  MpidrMatched = FALSE;
  SawFadt      = FALSE;
  SawMadt      = FALSE;
  SawGtdt      = FALSE;
  SawDsdt      = FALSE;

  for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
    if (CompareGuid (&gST->ConfigurationTable[Idx].VendorGuid, &gEfiAcpiTableGuid)) {
      Rsdp = (EFI_ACPI_5_1_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[Idx].VendorTable;
      break;
    }
  }

  if (Rsdp == NULL) {
    LogBoth (L"[ACPI]  FAIL: gEfiAcpiTableGuid (ACPI 2.0+/5.1) not found in SystemTable!\r\n");
  } else {
    BOOLEAN  RsdpCsumOk = CheckAcpiChecksum (Rsdp, 20) && CheckAcpiChecksum (Rsdp, Rsdp->Length);
    LogBoth (
      L"[ACPI]  RSDP @ 0x%p Rev=%u Len=%u XSDT=0x%08lx Checksum=%s\r\n",
      Rsdp,
      Rsdp->Revision,
      Rsdp->Length,
      Rsdp->XsdtAddress,
      RsdpCsumOk ? L"PASS" : L"FAIL"
      );

    if (RsdpCsumOk && Rsdp->XsdtAddress != 0) {
      EFI_ACPI_DESCRIPTION_HEADER  *Xsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
      BOOLEAN                      XsdtOk = CheckAcpiChecksum (Xsdt, Xsdt->Length);
      UINTN                        EntryCount = (Xsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT64);
      UINT64                       *Entries = (UINT64 *)(Xsdt + 1);

      LogBoth (
        L"  XSDT @ 0x%p Entries=%u Checksum=%s\r\n",
        Xsdt,
        EntryCount,
        XsdtOk ? L"PASS" : L"FAIL"
        );

      AcpiOk = XsdtOk;
      for (Idx = 0; Idx < EntryCount; Idx++) {
        EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Entries[Idx];
        CHAR16                       SigStr[5];
        BOOLEAN                      TblOk;

        if (Tbl == NULL) {
          continue;
        }
        SigToUnicode (Tbl->Signature, SigStr);
        TblOk = CheckAcpiChecksum (Tbl, Tbl->Length);
        if (!TblOk) {
          AcpiOk = FALSE;
        }
        LogBoth (
          L"  [%s] @ 0x%p Rev=%u Len=%u Checksum=%s\r\n",
          SigStr,
          Tbl,
          Tbl->Revision,
          Tbl->Length,
          TblOk ? L"PASS" : L"FAIL"
          );

        if (Tbl->Signature == EFI_ACPI_5_1_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
          EFI_ACPI_5_1_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_5_1_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
          SawFadt = TRUE;
          LogBoth (
            L"    FADT Rev=%u.%u PmProfile=%u Flags=0x%08x (HW_REDUCED=%u) ArmBootArch=0x%x XDsdt=0x%08lx\r\n",
            Fadt->Header.Revision,
            Fadt->MinorVersion,
            Fadt->PreferredPmProfile,
            Fadt->Flags,
            (Fadt->Flags & EFI_ACPI_5_1_HW_REDUCED_ACPI) ? 1 : 0,
            Fadt->ArmBootArch,
            Fadt->XDsdt
            );
          if (Fadt->XDsdt != 0) {
            EFI_ACPI_DESCRIPTION_HEADER  *Dsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Fadt->XDsdt;
            BOOLEAN                      DsdtOk = CheckAcpiChecksum (Dsdt, Dsdt->Length);
            SawDsdt = DsdtOk;
            LogBoth (
              L"    [DSDT] @ 0x%p Rev=%u Len=%u Checksum=%s\r\n",
              Dsdt,
              Dsdt->Revision,
              Dsdt->Length,
              DsdtOk ? L"PASS" : L"FAIL"
              );
          }
        } else if (Tbl->Signature == EFI_ACPI_5_1_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE) {
          SawMadt = TRUE;
          InspectMadt (Tbl, Mpidr & 0x00FFFFFFU, &MpidrMatched);
        } else if (Tbl->Signature == EFI_ACPI_5_1_GENERIC_TIMER_DESCRIPTION_TABLE_SIGNATURE) {
          EFI_ACPI_5_1_GENERIC_TIMER_DESCRIPTION_TABLE  *Gtdt = (EFI_ACPI_5_1_GENERIC_TIMER_DESCRIPTION_TABLE *)Tbl;
          SawGtdt = TRUE;
          LogBoth (
            L"    GTDT GSIVs: SecPL1=%u NonSecPL1=%u Virt=%u NonSecPL2=%u\r\n",
            Gtdt->SecurePL1TimerGSIV,
            Gtdt->NonSecurePL1TimerGSIV,
            Gtdt->VirtualTimerGSIV,
            Gtdt->NonSecurePL2TimerGSIV
            );
        }
      }
    }
  }

  //
  // 5. GOP, Touch & Storage Protocols
  //
  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (!EFI_ERROR (Status) && Gop != NULL && Gop->Mode != NULL) {
    LogBoth (
      L"[GOP]   %ux%u FB=0x%08lx Size=0x%lx\r\n",
      Gop->Mode->Info->HorizontalResolution,
      Gop->Mode->Info->VerticalResolution,
      (UINT64)Gop->Mode->FrameBufferBase,
      (UINT64)Gop->Mode->FrameBufferSize
      );
  } else {
    LogBoth (L"[GOP]   Not found (%r)\r\n", Status);
  }

  Status = gBS->LocateProtocol (&gEfiAbsolutePointerProtocolGuid, NULL, (VOID **)&Touch);
  if (!EFI_ERROR (Status) && Touch != NULL && Touch->Mode != NULL) {
    LogBoth (
      L"[TOUCH] AbsolutePointer ready (%lux%lu)\r\n",
      Touch->Mode->AbsoluteMaxX,
      Touch->Mode->AbsoluteMaxY
      );
  } else {
    LogBoth (L"[TOUCH] Not found (%r)\r\n", Status);
  }

  FsHandles = NULL;
  FsCount   = 0;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &FsCount,
                  &FsHandles
                  );
  if (!EFI_ERROR (Status)) {
    LogBoth (L"[FS]    %u FAT volume(s) mounted (microSD read-only ready)\r\n", FsCount);
    for (Idx = 0; Idx < FsCount; Idx++) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs;
      EFI_FILE_PROTOCOL                *Root;
      EFI_FILE_PROTOCOL                *File;

      if (!EFI_ERROR (gBS->HandleProtocol (FsHandles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs))) {
        if (!EFI_ERROR (Sfs->OpenVolume (Sfs, &Root))) {
          if (!EFI_ERROR (Root->Open (Root, &File, L"\\sources\\boot.wim", EFI_FILE_MODE_READ, 0))) {
            //
            // Read-only throughput benchmark: read up to 16 MiB in 64 KiB then 1 MiB chunks.
            //
            UINTN   Chunk;
            UINT8   *Buf = AllocatePool (1024 * 1024);
            for (Chunk = 64 * 1024; Buf != NULL && Chunk <= 1024 * 1024; Chunk *= 16) {
              UINT64  Total = 0;
              UINT64  T0, T1;
              UINTN   Sz;
              File->SetPosition (File, 0);
              T0 = GetPerformanceCounter ();
              while (Total < 8 * 1024 * 1024) {
                Sz = Chunk;
                if (EFI_ERROR (File->Read (File, &Sz, Buf)) || Sz == 0) {
                  break;
                }
                Total += Sz;
              }
              T1 = GetPerformanceCounter ();
              LogBoth (
                L"  FS%u: boot.wim read %lu KiB in %lu ms using %u KiB chunks (~%lu KiB/s)\r\n",
                Idx, Total / 1024, (T1 - T0) / 24000ULL, Chunk / 1024,
                (T1 > T0) ? (Total / 1024) * 24000000ULL / (T1 - T0) : 0
                );
            }
            if (Buf != NULL) {
              FreePool (Buf);
            }
            File->Close (File);
          }
          if (!EFI_ERROR (Root->Open (Root, &File, L"\\EFI\\Microsoft\\Boot\\BCD", EFI_FILE_MODE_READ, 0))) {
            LogBoth (L"  FS%u: Found \\EFI\\Microsoft\\Boot\\BCD\r\n", Idx);
            File->Close (File);
          }
          if (!EFI_ERROR (Root->Open (Root, &File, L"\\EFI\\BOOT\\BOOTARM.EFI", EFI_FILE_MODE_READ, 0))) {
            LogBoth (L"  FS%u: Found \\EFI\\BOOT\\BOOTARM.EFI\r\n", Idx);
            File->Close (File);
          }
          Root->Close (Root);
        }
      }
    }
    FreePool (FsHandles);
  } else {
    LogBoth (L"[FS]    No FAT volumes mounted (%r)\r\n", Status);
  }

  LogBoth (L"-------------------------------------------------------------------\r\n");
  LogBoth (
    L"SUMMARY: ACPI5.1=%s (FADT=%u MADT=%u GTDT=%u DSDT=%u) | MADT_MPIDR=%s | VFP/NEON=%s\r\n",
    (AcpiOk && SawFadt && SawMadt && SawGtdt && SawDsdt) ? L"PASS" : L"FAIL",
    SawFadt ? 1 : 0,
    SawMadt ? 1 : 0,
    SawGtdt ? 1 : 0,
    SawDsdt ? 1 : 0,
    MpidrMatched ? L"MATCH" : L"MISMATCH",
    (NeonRes == 0x12345678) ? L"PASS" : L"FAIL"
    );
  LogBoth (L"===================================================================\r\n");

  return EFI_SUCCESS;
}
