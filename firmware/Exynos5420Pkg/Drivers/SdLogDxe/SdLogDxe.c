/** @file
  SdLogDxe - Persist the UEFI boot log (ExynosLogRing @ 0x40F00000) and a
  platform register diagnostic to every writable FAT filesystem (microSD
  dw_mmc.2 and/or the eMMC ESP), so bring-up debugging never depends on the
  USB debug channel.

  Dumps happen:
    - when a SimpleFileSystem instance appears (protocol notify)
    - again at ReadyToBoot (latest state before a boot handoff)

  File written: \UEFI-BOOT.LOG (overwritten each dump)

  Diagnostic section (read-only MMIO, all verified Exynos 5420 / SM-T700):
    - PMU INFORM0-7 (reboot flags), PMU USB[DEV|HOST]_PHY_CONTROL
    - Wake-up GPIO GPX0/GPX1/GPX2 CON/DAT/PUD (buttons + touch ATTN)
    - pinctrl_2 GPG1 CON/DAT (TSP_RST)
    - USB3 DRD0 PHY (0x12100000), DWC3 GCTL/GSTS window, USB2 host PHY

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <ExynosLogRing.h>

//
// Raw log channel: our own RECOVERY partition (GPT LBA 131072, 10 MB) at
// offset +4 MiB - strictly beyond the flashed boot image (2.1 MB) which is
// the only part S-Boot ever reads. No Samsung partition is touched.
//
#define RAWLOG_PARTITION_LBA     131072U
#define RAWLOG_OFFSET_LBA        8192U   // +4 MiB, past the boot image
#define RAWLOG_MAGIC            SIGNATURE_32 ('K', 'L', 'O', 'G')
#define RAWLOG_SECTORS          128U    // 64 KiB (single proven transfer)
#define RAWLOG_MAGIC_LEN        4U

//
// Platform register map (read-only diagnostics)
//
#define EXYNOS_PMU_BASE            0x10040000U
#define PMU_INFORM(n)              (EXYNOS_PMU_BASE + 0x0800U + 4U * (n))
#define PMU_USBDEV_PHY_CONTROL     (EXYNOS_PMU_BASE + 0x0704U)
#define PMU_USBHOST_PHY_CONTROL    (EXYNOS_PMU_BASE + 0x070CU)

#define EXYNOS_GPX_BASE            0x13400C00U  // GPX0 CON; GPX1 +0x20, GPX2 +0x40
#define EXYNOS_GPG1_CON            0x140000A0U
#define EXYNOS_GPG1_DAT            0x140000A4U

#define EXYNOS_USB3_PHY_BASE       0x12100000U
#define EXYNOS_DWC3_BASE           0x12000000U
#define EXYNOS_USB2_PHY_BASE      0x12130000U

STATIC EFI_EVENT  mFsNotifyEvent = NULL;
STATIC EFI_EVENT  mReadyToBootEvent = NULL;
STATIC VOID      *mFsRegistration = NULL;
STATIC CHAR8      mDumpStage[24] = "notify";

//
// Dump buffer, pre-allocated ONCE at driver init (DXE dispatch context,
// uncontended) and reused by every dump. Builds 008-010 showed that a
// per-dump AllocateZeroPool of 1.125 MiB never yields a usable dump on this
// platform (silent NULL -> no dump; and the 010 retry path froze the box),
// while the init-time probe result lands early enough in the ring to be
// visible in the dump itself and on the dashboard ring console.
//
#define DIAG_BIG    0x10000U    // 64 KiB: single proven WriteBlocks size
#define DIAG_SMALL  0x8000U     // 32 KiB: builds 004-007 proven size

STATIC UINT8  *mDumpBuf     = NULL;
STATIC UINTN   mDumpBufSize = 0;

//
// Append a formatted line to a growing ASCII buffer.
//

typedef struct {
  CHAR8    *Buf;
  UINTN     Used;
  UINTN     Max;
} DIAG_CTX;

STATIC
VOID
DiagPrint (
  IN OUT DIAG_CTX  *Ctx,
  IN     CONST CHAR8 *Fmt,
  ...
  )
{
  VA_LIST  Args;

  if (Ctx->Used >= Ctx->Max - 1) {
    return;
  }

  VA_START (Args, Fmt);
  Ctx->Used += (UINTN)AsciiVSPrint (
                  Ctx->Buf + Ctx->Used,
                  (UINTN)(Ctx->Max - Ctx->Used),
                  Fmt,
                  Args
                  );
  VA_END (Args);
}

STATIC
VOID
DiagAddRegisters (
  IN OUT DIAG_CTX  *Ctx
  )
{
  UINT32  Idx;
  UINT32  Base;
  UINT32  Offset;

  DiagPrint (Ctx, "\r\n==== PLATFORM DIAGNOSTIC (%a) ====\r\n", mDumpStage);

  DiagPrint (Ctx, "-- PMU INFORM0-7 --\r\n");
  for (Idx = 0; Idx < 8; Idx++) {
    DiagPrint (Ctx, "INFORM%d  = 0x%08x\r\n", Idx, MmioRead32 (PMU_INFORM (Idx)));
  }

  DiagPrint (Ctx, "-- PMU USB PHY control --\r\n");
  DiagPrint (Ctx, "USBDEV_PHY_CONTROL   = 0x%08x\r\n", MmioRead32 (PMU_USBDEV_PHY_CONTROL));
  DiagPrint (Ctx, "USBHOST_PHY_CONTROL  = 0x%08x\r\n", MmioRead32 (PMU_USBHOST_PHY_CONTROL));

  DiagPrint (Ctx, "-- Wake-up GPIO GPX0/GPX1/GPX2 (CON/DAT/PUD) --\r\n");
  for (Idx = 0; Idx < 3; Idx++) {
    Base = EXYNOS_GPX_BASE + Idx * 0x20U;
    DiagPrint (
      Ctx,
      "GPX%d CON=0x%08x DAT=0x%08x PUD=0x%08x\r\n",
      Idx,
      MmioRead32 (Base),
      MmioRead32 (Base + 0x04U),
      MmioRead32 (Base + 0x08U)
      );
  }

  DiagPrint (Ctx, "-- pinctrl_2 GPG1 (TSP_RST) --\r\n");
  DiagPrint (Ctx, "GPG1 CON=0x%08x DAT=0x%08x\r\n", MmioRead32 (EXYNOS_GPG1_CON), MmioRead32 (EXYNOS_GPG1_DAT));

  DiagPrint (Ctx, "-- USB3 DRD0 PHY 0x12100000 (first 0x40) --\r\n");
  for (Offset = 0; Offset < 0x40U; Offset += 4U) {
    DiagPrint (Ctx, "USB3PHY+0x%02x = 0x%08x\r\n", Offset, MmioRead32 (EXYNOS_USB3_PHY_BASE + Offset));
  }

  DiagPrint (Ctx, "-- DWC3 0x12000000 (first 0x40) + GCTL/GSTS --\r\n");
  for (Offset = 0; Offset < 0x40U; Offset += 4U) {
    DiagPrint (Ctx, "DWC3+0x%02x   = 0x%08x\r\n", Offset, MmioRead32 (EXYNOS_DWC3_BASE + Offset));
  }

  DiagPrint (Ctx, "DWC3 GCTL (0xC110) = 0x%08x\r\n", MmioRead32 (EXYNOS_DWC3_BASE + 0xC110U));
  DiagPrint (Ctx, "DWC3 GSTS (0xC118) = 0x%08x\r\n", MmioRead32 (EXYNOS_DWC3_BASE + 0xC118U));
  DiagPrint (Ctx, "DWC3 GDBG (0xC124) = 0x%08x\r\n", MmioRead32 (EXYNOS_DWC3_BASE + 0xC124U));
  DiagPrint (Ctx, "DWC3 GUCTL (0xC2A0) = 0x%08x\r\n", MmioRead32 (EXYNOS_DWC3_BASE + 0xC2A0U));

  DiagPrint (Ctx, "-- USB2 host PHY 0x12130000 (first 0x30) --\r\n");
  for (Offset = 0; Offset < 0x30U; Offset += 4U) {
    DiagPrint (Ctx, "USB2PHY+0x%02x = 0x%08x\r\n", Offset, MmioRead32 (EXYNOS_USB2_PHY_BASE + Offset));
  }

  DiagPrint (Ctx, "==== END DIAGNOSTIC ====\r\n");
}

STATIC
VOID
DiagAddLogRing (
  IN OUT DIAG_CTX  *Ctx
  )
{
  volatile EXYNOS_LOG_RING  *Ring = LOG_RING;
  UINT32                    Start;
  UINT32                    Idx;
  UINT32                    Chunk;

  if (Ring->Magic != LOG_RING_MAGIC) {
    DiagPrint (Ctx, "\r\n[LOG RING INVALID: magic=0x%08x]\r\n", Ring->Magic);
    return;
  }

  DiagPrint (
    Ctx,
    "\r\n==== UEFI SERIAL RING: Head=%u FbCursor=0x%08x FbFlags=0x%08x ====\r\n",
    Ring->Head,
    Ring->FbCursor,
    Ring->FbFlags
    );

  //
  // Append the NEWEST bytes of the ring that fit in the remaining buffer:
  // with the 64 KiB buffer that is the last ~61 KiB of the boot log - the
  // launch/freeze point - instead of the oldest bytes (builds 004-007 kept
  // the start of every boot and always lost the interesting end).
  //
  {
    UINT32  Retained;
    UINT32  Space;

    Retained = (Ring->Head > (UINT32)LOG_RING_DATA_SIZE) ? (UINT32)LOG_RING_DATA_SIZE : Ring->Head;
    Space    = (UINT32)(Ctx->Max - 1 - Ctx->Used);
    Start    = (Retained > Space) ? (Ring->Head - Space) : (Ring->Head - Retained);
  }

  while (Ctx->Used < Ctx->Max - 1 && Start < Ring->Head) {
    Chunk = Ring->Head - Start;
    if (Chunk > (UINT32)(Ctx->Max - 1 - Ctx->Used)) {
      Chunk = (UINT32)(Ctx->Max - 1 - Ctx->Used);
    }

    for (Idx = 0; Idx < Chunk; Idx++) {
      Ctx->Buf[Ctx->Used + Idx] = (CHAR8)Ring->Data[(Start + Idx) % LOG_RING_DATA_SIZE];
    }

    Ctx->Used += Chunk;
    Start     += Chunk;
  }
}

/**
  Write the diagnostic + ring dump to the raw RESERVED2 partition (always
  works - no FAT, no microSD, no USB needed) and to every accessible FAT
  filesystem.
**/
STATIC
VOID
SdLogDump (
  VOID
  )
{
  EFI_STATUS                     Status;
  UINTN                          HandleCount;
  EFI_HANDLE                     *Handles;
  UINTN                          Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL              *Root;
  EFI_FILE_PROTOCOL              *File;
  UINTN                          Written;
  DIAG_CTX                       Ctx;
  EFI_TPL                        OldTpl;
  EFI_BLOCK_IO_PROTOCOL          *BlkIo;

  DEBUG ((DEBUG_INFO, "SdLogDxe: dump fired (stage %a, buffer 0x%x)\n", mDumpStage, (UINT32)mDumpBufSize));

  //
  // Use the buffer pre-allocated at init. Only if even that failed, try a
  // per-dump 32 KiB allocation (the proven size); never a per-dump big alloc.
  //
  Ctx.Buf  = (CHAR8 *)mDumpBuf;
  Ctx.Max  = mDumpBufSize;
  Ctx.Used = 32;   // reserve a 32-byte raw header (magic, length, stage)
  if (Ctx.Buf == NULL) {
    Ctx.Buf = AllocateZeroPool (DIAG_SMALL);
    Ctx.Max = (Ctx.Buf != NULL) ? DIAG_SMALL : 0;
    if (Ctx.Buf == NULL) {
      DEBUG ((DEBUG_ERROR, "SdLogDxe: no dump buffer available\n"));
      return;
    }

    DEBUG ((DEBUG_ERROR, "SdLogDxe: init buffer missing, per-dump 32K fallback\n"));
  }

  DiagAddRegisters (&Ctx);
  DiagAddLogRing (&Ctx);
  DEBUG ((DEBUG_INFO, "SdLogDxe: diag built, %u bytes\n", (UINT32)Ctx.Used));

  // Raw header: [0..3]=KLLOG magic, [4..7]=total length, [8..31]=stage
  *(UINT32 *)Ctx.Buf = RAWLOG_MAGIC;
  *(UINT32 *)(Ctx.Buf + 4) = (UINT32)Ctx.Used;
  CopyMem (Ctx.Buf + 8, mDumpStage, 16);

  //
  // 1. Raw dump to RESERVED2 (GPT partition at LBA 262144) - scan all
  //    BlockIo handles and pick the one whose media starts there.
  //
  HandleCount = 0;
  Handles     = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiBlockIoProtocolGuid,
                    NULL,
                    &HandleCount,
                    &Handles
                    )) && (HandleCount > 0))
  {
    for (Index = 0; Index < HandleCount; Index++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo))) {
        continue;
      }

      if ((BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent) {
        continue;
      }

      // Child BlockIo handles expose partition-relative LBAs with the
      // whole-disk handle still carrying Media->LowPartitionNum/... in
      // edk2: partitions have Media->RemovableMedia == disk. Match the
      // handle whose first sector address corresponds to LBA 262144 by
      // reading the GPT PMBR protective entry: compare against disk handles
      // only if the BlockIo Logical partition start is 262144.
      // The simplest reliable check: PartitionInfo via
      // EFI_PARTITION_INFO_PROTOCOL when available; fallback: skip.
      {
        EFI_PARTITION_INFO_PROTOCOL *PInfo = NULL;

        if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&PInfo)) &&
            (PInfo != NULL) &&
            (PInfo->Type == PARTITION_TYPE_GPT) &&
            (PInfo->Info.Gpt.StartingLBA == RAWLOG_PARTITION_LBA))
        {
          UINTN  TotalSectors;

          //
          // Found RECOVERY child BlockIo. Write only as many sectors as the
          // diag actually produced, as a single proven 64 KiB transfer. The
          // 013 guard had an off-by-one ((Used+4)/512 + 1 = 129 > 128 at a
          // full 64 KiB diag) and silently skipped the raw dump; guard on
          // the sector count directly.
          //
          TotalSectors = (BlkIo->Media->BlockSize > 0)
                         ? ((Ctx.Used + BlkIo->Media->BlockSize - 1) / BlkIo->Media->BlockSize)
                         : 0;
          if ((TotalSectors > 0) && (TotalSectors <= RAWLOG_SECTORS)) {
            UINTN  Chunk;
            UINTN  ChunkSectors;
            UINTN  Done;

            ChunkSectors = 65536U / BlkIo->Media->BlockSize;   // 128 sectors
            OldTpl       = gBS->RaiseTPL (TPL_CALLBACK);

            for (Done = 0; Done < TotalSectors; Done += ChunkSectors) {
              Chunk = ((TotalSectors - Done) < ChunkSectors) ? (TotalSectors - Done) : ChunkSectors;
              Status = BlkIo->WriteBlocks (
                       BlkIo,
                       BlkIo->Media->MediaId,
                       RAWLOG_OFFSET_LBA + Done,
                       Chunk * BlkIo->Media->BlockSize,
                       Ctx.Buf + (Done * BlkIo->Media->BlockSize)
                       );
              if (EFI_ERROR (Status)) {
                DEBUG ((DEBUG_ERROR, "SdLogDxe: chunk at sector %u -> %r\n", (UINT32)Done, Status));
                break;
              }
            }

            gBS->RestoreTPL (OldTpl);
            DEBUG ((DEBUG_INFO, "SdLogDxe: raw dump to RECOVERY (%u sectors) -> %r\n", (UINT32)TotalSectors, Status));
            break;
          }

          DEBUG ((DEBUG_ERROR, "SdLogDxe: raw dump skipped: %u sectors vs %u limit\n", (UINT32)((Ctx.Used + 511) / 512), (UINT32)RAWLOG_SECTORS));
        }
      }
    }

    if (Handles != NULL) {
      gBS->FreePool (Handles);
    }
  }

  //
  // 2. Dump to every FAT filesystem (microSD / any ESP).
  //
  HandleCount = 0;
  Handles     = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiSimpleFileSystemProtocolGuid,
                    NULL,
                    &HandleCount,
                    &Handles
                    )) && (HandleCount > 0))
  {
    OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
    DEBUG ((DEBUG_INFO, "SdLogDxe: %u FAT filesystem handle(s)\n", (UINT32)HandleCount));

    for (Index = 0; Index < HandleCount; Index++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
        continue;
      }

      if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
        DEBUG ((DEBUG_ERROR, "SdLogDxe: FS %u OpenVolume failed\n", (UINT32)Index));
        continue;
      }

      if (EFI_ERROR (Root->Open (Root, &File, L"UEFI-BOOT.LOG", EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
        DEBUG ((DEBUG_ERROR, "SdLogDxe: FS %u open UEFI-BOOT.LOG failed\n", (UINT32)Index));
        Root->Close (Root);
        continue;
      }

      File->SetPosition (File, 0);
      File->Flush (File);

      Written = Ctx.Used;
      Status  = File->Write (File, &Written, Ctx.Buf);
      File->Flush (File);
      File->Close (File);
      Root->Close (Root);

      if (!EFI_ERROR (Status)) {
        DEBUG ((DEBUG_INFO, "SdLogDxe: wrote %u bytes to UEFI-BOOT.LOG (handle %u)\n", (UINT32)Written, (UINT32)Index));
      } else {
        DEBUG ((DEBUG_ERROR, "SdLogDxe: FS %u write -> %r (wanted %u, wrote %u)\n", (UINT32)Index, Status, (UINT32)Ctx.Used, (UINT32)Written));
      }
    }

    gBS->RestoreTPL (OldTpl);
    gBS->FreePool (Handles);
  } else {
    DEBUG ((DEBUG_INFO, "SdLogDxe: no filesystem available yet (%r)\n", Status));
  }

  FreePool (Ctx.Buf);
}

STATIC
VOID
EFIAPI
SdLogFsNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  AsciiSPrint (mDumpStage, sizeof (mDumpStage), "fs-notify");
  SdLogDump ();
}

STATIC
VOID
EFIAPI
SdLogReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  AsciiSPrint (mDumpStage, sizeof (mDumpStage), "ready-to-boot");
  SdLogDump ();
}

EFI_STATUS
EFIAPI
SdLogDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  //
  // Pre-allocate the dump buffer ONCE, here, in the quiet DXE-dispatch
  // context. The probe result is logged early in the ring so it is always
  // inside the dump window and visible on the dashboard ring console.
  //
  mDumpBuf = AllocateZeroPool (DIAG_BIG);
  if (mDumpBuf != NULL) {
    mDumpBufSize = DIAG_BIG;
    DEBUG ((
      DEBUG_INFO,
      "SdLogDxe: pre-allocated 0x%x dump buffer at 0x%p (full-ring dumps)\n",
      (UINT32)DIAG_BIG,
      mDumpBuf
      ));
  } else {
    mDumpBuf = AllocateZeroPool (DIAG_SMALL);
    if (mDumpBuf != NULL) {
      mDumpBufSize = DIAG_SMALL;
      DEBUG ((DEBUG_ERROR, "SdLogDxe: 0x%x alloc FAILED at init, 0x%x fallback at 0x%p\n", (UINT32)DIAG_BIG, (UINT32)DIAG_SMALL, mDumpBuf));
    } else {
      DEBUG ((DEBUG_ERROR, "SdLogDxe: both init allocs failed - dumps will retry 32K per dump\n"));
    }
  }

  //
  // Dump whenever a filesystem shows up (microSD / ESP).
  //
  Status = gBS->CreateEvent (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  SdLogFsNotify,
                  NULL,
                  &mFsNotifyEvent
                  );
  if (!EFI_ERROR (Status)) {
    Status = gBS->RegisterProtocolNotify (
                    &gEfiSimpleFileSystemProtocolGuid,
                    mFsNotifyEvent,
                    &mFsRegistration
                    );
  }

  //
  // Dump again right before booting (latest state).
  //
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  SdLogReadyToBoot,
                  NULL,
                  &gEfiEventReadyToBootGuid,
                  &mReadyToBootEvent
                  );
  ASSERT_EFI_ERROR (Status);

  DEBUG ((DEBUG_INFO, "SdLogDxe: initialized (dumps UEFI-BOOT.LOG on FS + ReadyToBoot)\n"));
  return EFI_SUCCESS;
}
