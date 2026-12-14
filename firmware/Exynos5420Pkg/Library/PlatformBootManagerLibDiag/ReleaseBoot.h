// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private implementation included only by PlatformBm.c.
#include <Library/IoLib.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include "../../Include/ReleaseTrace.h"

STATIC EFI_GUID mSdGuid = {
  0x5420dc02, 0x805a, 0x4c68, { 0x9d, 0x02, 0x12, 0x22, 0x00, 0x00, 0x00, 0x02 }
};
STATIC EFI_GUID mEmmcGuid = {
  0x5420dc00, 0x805a, 0x4c68, { 0x9d, 0x00, 0x12, 0x20, 0x00, 0x00, 0x00, 0x00 }
};
STATIC CHAR16 mBootArm[] = L"\\EFI\\Microsoft\\Boot\\bootarm.efi";

STATIC
BOOLEAN
ReleaseSelectMode (VOID)
{
  EFI_GUID       Guid = RELEASE_TRACE_GUID;
  RELEASE_TRACE  *Trace;
  EFI_STATUS     Status;
  BOOLEAN        Diagnostic;

  // GPX0DAT, GPX0_2 active low. No timer, no key queue, no wait.
  // v6M (demande tao 13/12) : on garde UNIQUEMENT le chemin qui marche (celui
  // de Vol+ = DiagSeq), sans avoir a appuyer. Le chemin direct est abandonne.
  Diagnostic = TRUE;
  (VOID)MmioRead32 (0x13400C04U);
  Status = gBS->LocateProtocol (&Guid, NULL, (VOID **)&Trace);
  if (!EFI_ERROR (Status)) {
    Status = Trace->Start (Diagnostic);
  }
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "v6: trace unavailable %r\n", Status));
  }
  return Diagnostic;
}

// Return 2 for the SD ESP, 1 for another eligible filesystem, 0 to skip.
// DwMmcBuildDevicePath publishes a vendor node, not an SD messaging node.
STATIC
UINTN
ReleaseRank (EFI_HANDLE Handle)
{
  EFI_DEVICE_PATH_PROTOCOL     *Node;
  EFI_PARTITION_INFO_PROTOCOL  *Part;
  BOOLEAN                      Sd;
  BOOLEAN                      Gpt;
  VENDOR_DEVICE_PATH           *Vendor;
  HARDDRIVE_DEVICE_PATH        *Hd;

  Node = DevicePathFromHandle (Handle);
  if (Node == NULL) {
    return 0;
  }
  Sd = FALSE;
  Gpt = FALSE;
  for (; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (Node) == HW_VENDOR_DP) &&
        (DevicePathNodeLength (Node) >= sizeof (VENDOR_DEVICE_PATH))) {
      Vendor = (VENDOR_DEVICE_PATH *)Node;
      if (CompareGuid (&Vendor->Guid, &mEmmcGuid)) {
        return 0;
      }
      if (CompareGuid (&Vendor->Guid, &mSdGuid)) {
        Sd = TRUE;
      }
    }
    if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
        (DevicePathSubType (Node) == MEDIA_HARDDRIVE_DP) &&
        (DevicePathNodeLength (Node) == sizeof (HARDDRIVE_DEVICE_PATH))) {
      Hd = (HARDDRIVE_DEVICE_PATH *)Node;
      Gpt = (Hd->MBRType == MBR_TYPE_EFI_PARTITION_TABLE_HEADER) &&
            (Hd->SignatureType == SIGNATURE_TYPE_GUID);
    }
  }
  if (Sd && Gpt &&
      !EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiPartitionInfoProtocolGuid, (VOID **)&Part)) &&
      (Part->Type == PARTITION_TYPE_GPT) && Part->System) {
    return 2;
  }
  return 1;
}

STATIC
EFI_STATUS
ReleaseWindows (VOID)
{
  EFI_STATUS                      Status;
  EFI_HANDLE                      *Handles;
  UINTN                           Count;
  UINTN                           Index;
  UINTN                           Pass;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL               *Root;
  EFI_FILE_PROTOCOL               *File;
  EFI_DEVICE_PATH_PROTOCOL        *Full;
  EFI_DEVICE_PATH_PROTOCOL        *Path;
  EFI_BOOT_MANAGER_LOAD_OPTION    Option;
  UINT16                          Order;

  if (!PcdGetBool (PcdEmuVariableNvModeEnable)) {
    return EFI_UNSUPPORTED;
  }
  EfiBootManagerConnectAll ();
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                     NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Full = NULL;
  Path = NULL;
  for (Pass = 2; (Pass != 0) && (Full == NULL); --Pass) {
    for (Index = 0; Index < Count; ++Index) {
      if (ReleaseRank (Handles[Index]) != Pass) {
        continue;
      }
      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
      if (EFI_ERROR (Status) || EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
        continue;
      }
      Status = Root->Open (Root, &File, mBootArm, EFI_FILE_MODE_READ, 0);
      Root->Close (Root);
      if (EFI_ERROR (Status)) {
        continue;
      }
      File->Close (File);
      Full = FileDevicePath (Handles[Index], mBootArm);
      if (Full == NULL) {
        FreePool (Handles);
        return EFI_OUT_OF_RESOURCES;
      }
      Path = Full;
      if (Pass == 2) {
        // Short-form HD(GPT,...)/File. BDS expands it using the partition GUID.
        while (!IsDevicePathEnd (Path) &&
               ((DevicePathType (Path) != MEDIA_DEVICE_PATH) ||
                (DevicePathSubType (Path) != MEDIA_HARDDRIVE_DP))) {
          Path = NextDevicePathNode (Path);
        }
      }
      break;
    }
  }
  FreePool (Handles);
  if (Full == NULL) {
    return EFI_NOT_FOUND;
  }
  Status = EfiBootManagerInitializeLoadOption (
             &Option, 0, LoadOptionTypeBoot, LOAD_OPTION_ACTIVE,
             L"Windows Boot Manager", Path, NULL, 0
             );
  FreePool (Full);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = EfiBootManagerLoadOptionToVariable (&Option);
  if (!EFI_ERROR (Status)) {
    Order = 0;
    Status = gRT->SetVariable (
                    L"BootOrder", &gEfiGlobalVariableGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                    EFI_VARIABLE_RUNTIME_ACCESS, sizeof (Order), &Order
                    );
  }
  if (!EFI_ERROR (Status)) {
    // Use BDS explicitly before generic BootNext/menu/recovery processing.
    EfiBootManagerBoot (&Option);
    Status = Option.Status;
  }
  EfiBootManagerFreeLoadOption (&Option);
  return Status;
}

STATIC
VOID
ReleaseReturned (EFI_STATUS Status)
{
  // Never silently fall through to a different device or an automatic export.
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  Print (L"v6: boot returned (%r). Restart holding Vol+ for DiagSeq.\r\n", Status);
  CpuDeadLoop ();
}
