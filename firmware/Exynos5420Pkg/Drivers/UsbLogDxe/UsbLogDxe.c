/** @file
  USB boot log + debug channel (EFI_USBFN_IO_PROTOCOL client) for
  Samsung Galaxy Tab S 10.5 LTE (SM-T805Y / chagalllte / Exynos 5420).

  Publishes vendor USB 2.0 High-Speed device 1209:0001 with two interfaces so
  a log receiver (scripts/usblog.py) and an interactive debug tool
  (scripts/usbdbg.py) can attach simultaneously:

  - Interface 0, bulk IN 0x81: streams the 1 MiB boot log ring
    (ExynosLogRing.h at 0x40F00000), emitting every DEBUG() byte captured
    since PrePi entry and live output thereafter. Read position survives USB
    bus resets up to one full ring of history.
  - Interface 1, bulk OUT 0x02 / IN 0x82: debug commands (ping, memory read,
    32-bit write, reboot to normal/download/recovery, FAT volume listing and
    file read/write).

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Guid/ConsoleInDevice.h>
#include <Guid/FileInfo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/UsbFunctionIo.h>

#include <ExynosLogRing.h>

#define USBLOG_VID         0x1209
#define USBLOG_PID         0x0001
#define USBLOG_CHUNK       4096
#define USBLOG_POLL_100NS  (10 * 10000)   // 10 ms

//
// Debug channel wire format (little endian).
//
#define USBDBG_REQ_MAGIC    SIGNATURE_32 ('U', 'D', 'B', 'G')
#define USBDBG_RSP_MAGIC    SIGNATURE_32 ('U', 'D', 'B', 'R')
#define USBDBG_MAX_READ     4096
#define USBDBG_MAX_PAYLOAD  4096

#define USBDBG_PING         1   // -> "PONG"
#define USBDBG_READ         2   // Arg0 address, Arg1 length (<= 4096)
#define USBDBG_WRITE32      3   // Arg0 address, Arg1 value
#define USBDBG_RESET        4   // Arg0: 0 normal, 1 download, 4 recovery
#define USBDBG_VOLUMES      5   // -> "index: device path" lines
#define USBDBG_FOPEN        6   // Arg0 volume | (mode << 8) (1 = write), payload ASCII path
#define USBDBG_FWRITE       7   // payload appended to the open file
#define USBDBG_FREAD        8   // Arg0 length (<= 4096) -> next bytes (short = EOF)
#define USBDBG_FCLOSE       9   // flush + close
#define USBDBG_KEY          10  // Arg0 scan, Arg1 unicode; or payload ASCII keystrokes

#define USBDBG_OK           0
#define USBDBG_EBADCMD      1
#define USBDBG_EBADARG      2
#define USBDBG_EFILE        3   // + EFI status in Reply.Reserved

typedef struct {
  UINT32  Magic;
  UINT32  Command;
  UINT32  Arg0;
  UINT32  Arg1;
} USBDBG_HEADER;

typedef struct {
  UINT32  Magic;
  UINT32  Status;
  UINT32  Length;
  UINT32  Reserved;
} USBDBG_REPLY;

STATIC EFI_USB_DEVICE_DESCRIPTOR  mDevice = {
  sizeof (EFI_USB_DEVICE_DESCRIPTOR), USB_DESC_TYPE_DEVICE,
  0x0200, 0x00, 0x00, 0x00, 64,
  USBLOG_VID, USBLOG_PID, 0x0102,
  1, 2, 3, 1
};

STATIC EFI_USB_CONFIG_DESCRIPTOR  mConfig = {
  sizeof (EFI_USB_CONFIG_DESCRIPTOR), USB_DESC_TYPE_CONFIG,
  0, 2, 1, 0, 0x80, 250
};

STATIC EFI_USB_INTERFACE_DESCRIPTOR  mInterface = {
  sizeof (EFI_USB_INTERFACE_DESCRIPTOR), USB_DESC_TYPE_INTERFACE,
  0, 0, 1, 0xFF, 0x00, 0x00, 0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  mEpIn = {
  sizeof (EFI_USB_ENDPOINT_DESCRIPTOR), USB_DESC_TYPE_ENDPOINT,
  0x81, USB_ENDPOINT_BULK, 512, 0
};

STATIC EFI_USB_INTERFACE_DESCRIPTOR  mDbgInterface = {
  sizeof (EFI_USB_INTERFACE_DESCRIPTOR), USB_DESC_TYPE_INTERFACE,
  1, 0, 2, 0xFF, 0x00, 0x00, 0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  mDbgEpOut = {
  sizeof (EFI_USB_ENDPOINT_DESCRIPTOR), USB_DESC_TYPE_ENDPOINT,
  0x02, USB_ENDPOINT_BULK, 512, 0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  mDbgEpIn = {
  sizeof (EFI_USB_ENDPOINT_DESCRIPTOR), USB_DESC_TYPE_ENDPOINT,
  0x82, USB_ENDPOINT_BULK, 512, 0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  *mEndpoints[]    = { &mEpIn };
STATIC EFI_USB_ENDPOINT_DESCRIPTOR  *mDbgEndpoints[] = { &mDbgEpOut, &mDbgEpIn };
STATIC EFI_USB_INTERFACE_INFO       mIntfInfo        = { &mInterface, mEndpoints };
STATIC EFI_USB_INTERFACE_INFO       mDbgIntfInfo     = { &mDbgInterface, mDbgEndpoints };
STATIC EFI_USB_INTERFACE_INFO       *mIntfTable[]    = { &mIntfInfo, &mDbgIntfInfo };
STATIC EFI_USB_CONFIG_INFO          mConfigInfo      = { &mConfig, mIntfTable };
STATIC EFI_USB_CONFIG_INFO          *mConfigTable[]  = { &mConfigInfo };
STATIC EFI_USB_DEVICE_INFO          mDeviceInfo      = { &mDevice, mConfigTable };

STATIC EFI_USBFN_IO_PROTOCOL  *mIo;
STATIC EFI_EVENT              mPoll;
STATIC BOOLEAN                mTxBusy;
STATIC UINT32                 mReadPos;         // ring position already sent
STATIC UINT32                 mTxEnd;           // ring position after mTx
STATIC UINT8                  mTx[USBLOG_CHUNK];
STATIC UINT8                  mEp0[64];

//
// Debug channel state.
//
#define DBG_EP  2
STATIC BOOLEAN                mDbgRxPosted;
STATIC BOOLEAN                mDbgTxBusy;
STATIC UINT8                  mDbgRx[sizeof (USBDBG_HEADER) + USBDBG_MAX_PAYLOAD];
STATIC EFI_FILE_PROTOCOL      *mDbgFile;
STATIC BOOLEAN                mDbgFileWrite;
STATIC UINT8                  mDbgTx[sizeof (USBDBG_REPLY) + USBDBG_MAX_READ];
STATIC INT32                  mPendingReset = -1;

//
// Virtual USB keyboard (EFI_SIMPLE_TEXT_INPUT[_EX]_PROTOCOL) so usbdbg.py
// can type directly into UEFI Shell and Boot Manager over interface 1.
//
#define USBKEY_QUEUE_CAP  256

typedef struct {
  LIST_ENTRY                   Link;
  EFI_KEY_DATA                 KeyData;
  EFI_KEY_NOTIFY_FUNCTION      NotifyFn;
} USBKEY_NOTIFY;

typedef struct {
  VENDOR_DEVICE_PATH           Vendor;
  EFI_DEVICE_PATH_PROTOCOL     End;
} USBKEY_DEVICE_PATH;

STATIC USBKEY_DEVICE_PATH  mUsbKeyDevPath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    { 0x542005b2, 0x805a, 0x4c68, { 0xba, 0x02, 0x63, 0x68, 0x61, 0x67, 0x61, 0x6c } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      (UINT8)(sizeof (EFI_DEVICE_PATH_PROTOCOL)),
      (UINT8)((sizeof (EFI_DEVICE_PATH_PROTOCOL)) >> 8)
    }
  }
};

STATIC EFI_INPUT_KEY                      mKeyQueue[USBKEY_QUEUE_CAP];
STATIC UINTN                              mKeyHead  = 0;
STATIC UINTN                              mKeyTail  = 0;
STATIC UINTN                              mKeyCount = 0;
STATIC LIST_ENTRY                         mKeyNotifyList;
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     mUsbTextIn;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  mUsbTextInEx;

STATIC
VOID
UsbKeyEnqueue (
  IN UINT16  ScanCode,
  IN CHAR16  UnicodeChar
  )
{
  EFI_KEY_DATA   KeyData;
  LIST_ENTRY     *Link;
  USBKEY_NOTIFY  *Entry;

  ZeroMem (&KeyData, sizeof (KeyData));
  KeyData.Key.ScanCode    = ScanCode;
  KeyData.Key.UnicodeChar = UnicodeChar;

  for (Link = GetFirstNode (&mKeyNotifyList);
       !IsNull (&mKeyNotifyList, Link);
       Link = GetNextNode (&mKeyNotifyList, Link))
  {
    Entry = BASE_CR (Link, USBKEY_NOTIFY, Link);
    if ((Entry->NotifyFn != NULL) &&
        ((Entry->KeyData.Key.ScanCode == 0) || (Entry->KeyData.Key.ScanCode == ScanCode)) &&
        ((Entry->KeyData.Key.UnicodeChar == 0) || (Entry->KeyData.Key.UnicodeChar == UnicodeChar)))
    {
      Entry->NotifyFn (&KeyData);
    }
  }

  if (mKeyCount < USBKEY_QUEUE_CAP) {
    mKeyQueue[mKeyTail].ScanCode    = ScanCode;
    mKeyQueue[mKeyTail].UnicodeChar = UnicodeChar;
    mKeyTail                        = (mKeyTail + 1) % USBKEY_QUEUE_CAP;
    mKeyCount++;
  }

  if (mUsbTextIn.WaitForKey != NULL) {
    gBS->SignalEvent (mUsbTextIn.WaitForKey);
  }

  if (mUsbTextInEx.WaitForKeyEx != NULL) {
    gBS->SignalEvent (mUsbTextInEx.WaitForKeyEx);
  }
}

STATIC
EFI_STATUS
UsbKeyDequeue (
  OUT EFI_INPUT_KEY  *Key
  )
{
  EFI_TPL  OldTpl;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (mKeyCount == 0) {
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;
  }

  *Key     = mKeyQueue[mKeyHead];
  mKeyHead = (mKeyHead + 1) % USBKEY_QUEUE_CAP;
  mKeyCount--;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
UsbKeyWaitForKey (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mKeyCount > 0) {
    gBS->SignalEvent (Event);
  }
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  EFI_TPL  OldTpl;

  OldTpl    = gBS->RaiseTPL (TPL_NOTIFY);
  mKeyHead  = 0;
  mKeyTail  = 0;
  mKeyCount = 0;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  return UsbKeyDequeue (Key);
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInExReset (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  return UsbTextInReset (&mUsbTextIn, ExtendedVerification);
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInExReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  EFI_STATUS  Status;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (KeyData, sizeof (*KeyData));
  Status = UsbKeyDequeue (&KeyData->Key);
  if (!EFI_ERROR (Status)) {
    KeyData->KeyState.KeyShiftState  = EFI_SHIFT_STATE_VALID;
    KeyData->KeyState.KeyToggleState = EFI_TOGGLE_STATE_VALID;
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInExSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInExRegisterNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  USBKEY_NOTIFY  *Entry;

  if ((KeyData == NULL) || (KeyNotificationFunction == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Entry = AllocateZeroPool (sizeof (*Entry));
  if (Entry == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (&Entry->KeyData, KeyData, sizeof (*KeyData));
  Entry->NotifyFn = KeyNotificationFunction;
  InsertTailList (&mKeyNotifyList, &Entry->Link);
  *NotifyHandle = Entry;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UsbTextInExUnregisterNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  LIST_ENTRY  *Link;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  for (Link = GetFirstNode (&mKeyNotifyList);
       !IsNull (&mKeyNotifyList, Link);
       Link = GetNextNode (&mKeyNotifyList, Link))
  {
    if (BASE_CR (Link, USBKEY_NOTIFY, Link) == NotificationHandle) {
      RemoveEntryList (Link);
      FreePool (NotificationHandle);
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

STATIC
VOID
UsbKeyInstall (
  VOID
  )
{
  EFI_HANDLE  Handle;

  InitializeListHead (&mKeyNotifyList);
  mUsbTextIn.Reset               = UsbTextInReset;
  mUsbTextIn.ReadKeyStroke       = UsbTextInReadKeyStroke;
  mUsbTextInEx.Reset             = UsbTextInExReset;
  mUsbTextInEx.ReadKeyStrokeEx   = UsbTextInExReadKeyStroke;
  mUsbTextInEx.SetState          = UsbTextInExSetState;
  mUsbTextInEx.RegisterKeyNotify = UsbTextInExRegisterNotify;
  mUsbTextInEx.UnregisterKeyNotify = UsbTextInExUnregisterNotify;

  gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, UsbKeyWaitForKey, NULL, &mUsbTextIn.WaitForKey);
  gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, UsbKeyWaitForKey, NULL, &mUsbTextInEx.WaitForKeyEx);

  Handle = NULL;
  gBS->InstallMultipleProtocolInterfaces (
         &Handle,
         &gEfiDevicePathProtocolGuid,
         &mUsbKeyDevPath,
         &gEfiSimpleTextInProtocolGuid,
         &mUsbTextIn,
         &gEfiSimpleTextInputExProtocolGuid,
         &mUsbTextInEx,
         &gEfiConsoleInDeviceGuid,
         NULL,
         NULL
         );
}

#define USBLOG_WCID_VENDOR_CODE  0x20

//
// Microsoft OS 1.0 String Descriptor (index 0xEE): "MSFT100" + vendor code 0x20
//
STATIC CONST UINT8  mMsOsStringDesc[18] = {
  18, USB_DESC_TYPE_STRING,
  'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0, '0', 0,
  USBLOG_WCID_VENDOR_CODE, 0x00
};

//
// Microsoft OS 1.0 Extended Compat ID Descriptor (WINUSB for Interface 0 and Interface 1)
//
STATIC CONST UINT8  mMsOsCompatIdDesc[64] = {
  // Header (16 bytes)
  0x40, 0x00, 0x00, 0x00,  // dwLength = 64
  0x00, 0x01,              // bcdVersion = 1.00
  0x04, 0x00,              // wIndex = Extended Compat ID
  0x02,                    // bCount = 2 interfaces
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // Function 0: Interface 0 -> WINUSB (24 bytes)
  0x00,                    // bFirstInterfaceNumber = 0
  0x01,                    // Reserved
  'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // Function 1: Interface 1 -> WINUSB (24 bytes)
  0x01,                    // bFirstInterfaceNumber = 1
  0x01,                    // Reserved
  'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

/**
  GET_DESCRIPTOR(STRING) + Microsoft OS 1.0 WCID (WinUSB auto-bind on Windows).
**/
STATIC
VOID
UsbLogSetup (
  IN EFI_USB_DEVICE_REQUEST  *Req
  )
{
  CONST CHAR16  *Str;
  UINTN         Size;
  UINTN         Index;
  BOOLEAN       Stall;

  // Microsoft OS 1.0 Extended Compat ID vendor request (wIndex == 0x0004)
  if (((Req->RequestType & 0x60) == 0x40) &&
      (Req->Request == USBLOG_WCID_VENDOR_CODE) &&
      (Req->Index == 0x0004))
  {
    Size = MIN (sizeof (mMsOsCompatIdDesc), (UINTN)Req->Length);
    CopyMem (mEp0, mMsOsCompatIdDesc, Size);
    mIo->Transfer (mIo, 0, EfiUsbEndpointDirectionDeviceTx, &Size, mEp0);
    return;
  }

  if ((Req->Request != USB_REQ_GET_DESCRIPTOR) ||
      ((Req->Value >> 8) != USB_DESC_TYPE_STRING)) {
    Stall = TRUE;
    mIo->SetEndpointStallState (mIo, 0, EfiUsbEndpointDirectionDeviceTx, &Stall);
    return;
  }

  if ((Req->Value & 0xFF) == 0xEE) {
    Size = MIN (sizeof (mMsOsStringDesc), (UINTN)Req->Length);
    CopyMem (mEp0, mMsOsStringDesc, Size);
    mIo->Transfer (mIo, 0, EfiUsbEndpointDirectionDeviceTx, &Size, mEp0);
    return;
  }

  switch (Req->Value & 0xFF) {
    case 0:  Str = NULL;                          break;  // language IDs
    case 1:  Str = L"Samsung";                    break;
    case 2:  Str = L"Galaxy Tab S 10.5 UEFI log"; break;
    default: Str = L"SM-T805Y";                   break;
  }

  mEp0[1] = USB_DESC_TYPE_STRING;
  if (Str == NULL) {
    mEp0[2] = 0x09;   // en-US
    mEp0[3] = 0x04;
    Size    = 4;
  } else {
    Size = 2;
    for (Index = 0; (Str[Index] != 0) && (Size + 2 <= sizeof (mEp0)); Index++) {
      mEp0[Size++] = (UINT8)Str[Index];
      mEp0[Size++] = (UINT8)(Str[Index] >> 8);
    }
  }
  mEp0[0] = (UINT8)Size;

  Size = MIN (Size, (UINTN)Req->Length);
  mIo->Transfer (mIo, 0, EfiUsbEndpointDirectionDeviceTx, &Size, mEp0);
}

/**
  Queue the next piece of unsent log from LOG_RING, if any.
**/
STATIC
VOID
UsbLogKick (
  VOID
  )
{
  UINT32  Head;
  UINT32  Pending;
  UINT32  Index;
  UINTN   Size;

  if (mTxBusy) {
    return;
  }

  if (LOG_RING->Magic != LOG_RING_MAGIC) {
    return;
  }

  Head = LOG_RING->Head;
  if (Head - mReadPos > LOG_RING_DATA_SIZE) {
    mReadPos = Head - LOG_RING_DATA_SIZE;   // fell a whole ring behind
  }

  Pending = MIN (Head - mReadPos, (UINT32)USBLOG_CHUNK);
  if (Pending == 0) {
    return;
  }

  //
  // Copy out of the ring because DEBUG() may append while DMA is in flight.
  // Stop one byte short of a 512-byte multiple so every transfer ends in a
  // short packet and the host bulk read returns immediately without a ZLP.
  //
  if ((Pending % 512) == 0) {
    Pending--;
  }
  for (Index = 0; Index < Pending; Index++) {
    mTx[Index] = LOG_RING->Data[(mReadPos + Index) % LOG_RING_DATA_SIZE];
  }

  Size = Pending;
  if (!EFI_ERROR (mIo->Transfer (mIo, 1, EfiUsbEndpointDirectionDeviceTx, &Size, mTx))) {
    mTxEnd  = mReadPos + Pending;
    mTxBusy = TRUE;
  }
}

/**
  Keep one command receive armed on EP 0x02.
**/
STATIC
VOID
DbgPostRx (
  VOID
  )
{
  UINTN  Size;

  if (mDbgRxPosted) {
    return;
  }
  Size = sizeof (mDbgRx);
  if (!EFI_ERROR (mIo->Transfer (mIo, DBG_EP, EfiUsbEndpointDirectionDeviceRx, &Size, mDbgRx))) {
    mDbgRxPosted = TRUE;
  }
}

/**
  Reboot via ExynosResetLib (PMU INFORM3 mode magic + SWRESET).
**/
STATIC
VOID
DbgReset (
  IN UINT32  Mode
  )
{
  CONST CHAR16  *Name;

  Name = (Mode == 1) ? L"download" : (Mode == 4) ? L"recovery" : NULL;
  DEBUG ((DEBUG_INFO, "UsbDbg: reset (%s)\n", (Name != NULL) ? Name : L"normal"));
  if (Name != NULL) {
    gRT->ResetSystem (EfiResetPlatformSpecific, EFI_SUCCESS, StrSize (Name), (VOID *)Name);
  }
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
}

/**
  Open root directory of the Index-th FAT volume.
**/
STATIC
EFI_STATUS
DbgOpenVolume (
  IN  UINTN              Index,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = EFI_NOT_FOUND;
  if (Index < Count) {
    Status = gBS->HandleProtocol (
                    Handles[Index],
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&Fs
                    );
    if (!EFI_ERROR (Status)) {
      Status = Fs->OpenVolume (Fs, Root);
    }
  }
  FreePool (Handles);
  return Status;
}

/**
  Format "index: device path" per mounted FAT volume into Out (ASCII).
**/
STATIC
UINT32
DbgListVolumes (
  OUT CHAR8  *Out,
  IN  UINTN  OutSize
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;
  UINTN       Used;
  CHAR16      *Text;

  Used = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (
                        ByProtocol,
                        &gEfiSimpleFileSystemProtocolGuid,
                        NULL,
                        &Count,
                        &Handles
                        ))) {
    return 0;
  }
  for (Index = 0; (Index < Count) && (Used + 1 < OutSize); Index++) {
    Text  = ConvertDevicePathToText (DevicePathFromHandle (Handles[Index]), TRUE, TRUE);
    Used += AsciiSPrint (
              Out + Used,
              OutSize - Used,
              "%u: %s\n",
              Index,
              (Text != NULL) ? Text : L"?"
              );
    if (Text != NULL) {
      FreePool (Text);
    }
  }
  FreePool (Handles);
  return (UINT32)Used;
}

/**
  FOPEN: Arg0 bits 7:0 volume, bit 8 write. Payload: ASCII path.
**/
STATIC
EFI_STATUS
DbgFileOpen (
  IN UINT32       Arg0,
  IN CONST UINT8  *Payload,
  IN UINTN        Length
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  CHAR16             Path[256];
  UINTN              Index;
  BOOLEAN            Write;

  if (mDbgFile != NULL) {
    mDbgFile->Close (mDbgFile);
    mDbgFile = NULL;
  }
  if ((Length == 0) || (Length >= ARRAY_SIZE (Path))) {
    return EFI_INVALID_PARAMETER;
  }
  for (Index = 0; Index < Length; Index++) {
    Path[Index] = Payload[Index];
  }
  Path[Length] = L'\0';
  Write        = ((Arg0 >> 8) & 1) != 0;

  Status = DbgOpenVolume (Arg0 & 0xFF, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Write) {
    if (!EFI_ERROR (Root->Open (
                            Root,
                            &mDbgFile,
                            Path,
                            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
                            0
                            ))) {
      mDbgFile->Delete (mDbgFile);
      mDbgFile = NULL;
    }
    Status = Root->Open (
                     Root,
                     &mDbgFile,
                     Path,
                     EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                     0
                     );
  } else {
    Status = Root->Open (Root, &mDbgFile, Path, EFI_FILE_MODE_READ, 0);
  }
  if (EFI_ERROR (Status)) {
    mDbgFile = NULL;
  }
  mDbgFileWrite = Write;
  Root->Close (Root);
  return Status;
}

/**
  Execute one debug command from mDbgRx and transmit its reply on EP 0x82.
**/
STATIC
VOID
DbgHandle (
  IN UINTN  Length
  )
{
  USBDBG_HEADER  Req;
  USBDBG_REPLY   *Rsp;
  UINT8          *Data;
  UINT32         Index;
  UINTN          Size;
  UINT8          *Payload;
  UINTN          PayloadLength;
  EFI_STATUS     Status;

  Rsp  = (USBDBG_REPLY *)mDbgTx;
  Data = mDbgTx + sizeof (USBDBG_REPLY);
  ZeroMem (Rsp, sizeof (*Rsp));
  Rsp->Magic  = USBDBG_RSP_MAGIC;
  Rsp->Status = USBDBG_OK;

  CopyMem (&Req, mDbgRx, MIN (Length, sizeof (Req)));
  Payload       = mDbgRx + sizeof (USBDBG_HEADER);
  PayloadLength = (Length > sizeof (Req)) ? (Length - sizeof (Req)) : 0;
  Status        = EFI_SUCCESS;
  if ((Length < sizeof (Req)) || (Req.Magic != USBDBG_REQ_MAGIC)) {
    Rsp->Status = USBDBG_EBADCMD;
  } else {
    switch (Req.Command) {
      case USBDBG_PING:
        CopyMem (Data, "PONG", 4);
        Rsp->Length = 4;
        break;

      case USBDBG_READ:
        if ((Req.Arg1 == 0) || (Req.Arg1 > USBDBG_MAX_READ)) {
          Rsp->Status = USBDBG_EBADARG;
          break;
        }
        if (((Req.Arg0 | Req.Arg1) & 3) == 0) {
          for (Index = 0; Index < Req.Arg1; Index += 4) {
            *(UINT32 *)(Data + Index) = MmioRead32 (Req.Arg0 + Index);
          }
        } else {
          for (Index = 0; Index < Req.Arg1; Index++) {
            Data[Index] = MmioRead8 (Req.Arg0 + Index);
          }
        }
        Rsp->Length = Req.Arg1;
        break;

      case USBDBG_WRITE32:
        if ((Req.Arg0 & 3) != 0) {
          Rsp->Status = USBDBG_EBADARG;
          break;
        }
        MmioWrite32 (Req.Arg0, Req.Arg1);
        break;

      case USBDBG_RESET:
        mPendingReset = (INT32)Req.Arg0;
        break;

      case USBDBG_VOLUMES:
        Rsp->Length = DbgListVolumes ((CHAR8 *)Data, USBDBG_MAX_READ);
        break;

      case USBDBG_FOPEN:
        Status = DbgFileOpen (Req.Arg0, Payload, PayloadLength);
        break;

      case USBDBG_FWRITE:
        if (mDbgFile == NULL) {
          Status = EFI_NOT_READY;
          break;
        }
        Size   = PayloadLength;
        Status = mDbgFile->Write (mDbgFile, &Size, Payload);
        if (!EFI_ERROR (Status) && (Size != PayloadLength)) {
          Status = EFI_VOLUME_FULL;
        }
        break;

      case USBDBG_FREAD:
        if ((mDbgFile == NULL) || (Req.Arg0 > USBDBG_MAX_READ)) {
          Status = (mDbgFile == NULL) ? EFI_NOT_READY : EFI_INVALID_PARAMETER;
          break;
        }
        Size   = Req.Arg0;
        Status = mDbgFile->Read (mDbgFile, &Size, Data);
        if (!EFI_ERROR (Status)) {
          if ((Size != 0) && (Size < Req.Arg0) &&
              (((sizeof (USBDBG_REPLY) + Size) % 512) == 0)) {
            UINT64  Pos;

            mDbgFile->GetPosition (mDbgFile, &Pos);
            mDbgFile->SetPosition (mDbgFile, Pos - 1);
            Size--;
          }
          Rsp->Length = (UINT32)Size;
        }
        break;

      case USBDBG_FCLOSE:
        if (mDbgFile != NULL) {
          if (mDbgFileWrite) {
            Status = mDbgFile->Flush (mDbgFile);
          }
          mDbgFile->Close (mDbgFile);
          mDbgFile = NULL;
        }
        break;

      case USBDBG_KEY:
        if (PayloadLength > 0) {
          for (Index = 0; Index < PayloadLength; Index++) {
            UINT8  Ch = Payload[Index];
            if ((Ch == '\r') || (Ch == '\n')) {
              UsbKeyEnqueue (SCAN_NULL, CHAR_CARRIAGE_RETURN);
            } else if (Ch == 0x1B) {
              UsbKeyEnqueue (SCAN_ESC, CHAR_NULL);
            } else if ((Ch == 0x08) || (Ch == 0x7F)) {
              UsbKeyEnqueue (SCAN_NULL, CHAR_BACKSPACE);
            } else {
              UsbKeyEnqueue (SCAN_NULL, (CHAR16)Ch);
            }
          }
        } else {
          UsbKeyEnqueue ((UINT16)Req.Arg0, (CHAR16)Req.Arg1);
        }
        break;

      default:
        Rsp->Status = USBDBG_EBADCMD;
        break;
    }
  }

  if (EFI_ERROR (Status)) {
    Rsp->Status   = USBDBG_EFILE;
    Rsp->Reserved = (UINT32)Status;
    Rsp->Length   = 0;
  }

  Size = sizeof (USBDBG_REPLY) + Rsp->Length;
  if (!EFI_ERROR (mIo->Transfer (mIo, DBG_EP, EfiUsbEndpointDirectionDeviceTx, &Size, mDbgTx))) {
    mDbgTxBusy = TRUE;
  } else if (mPendingReset >= 0) {
    DbgReset ((UINT32)mPendingReset);
  }
}

STATIC
VOID
EFIAPI
UsbLogPoll (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_USBFN_MESSAGE          Msg;
  EFI_USBFN_MESSAGE_PAYLOAD  Payload;
  UINTN                      Size;

  for ( ; ; ) {
    Size = sizeof (Payload);
    if (EFI_ERROR (mIo->EventHandler (mIo, &Msg, &Size, &Payload)) ||
        (Msg == EfiUsbMsgNone)) {
      break;
    }

    switch (Msg) {
      case EfiUsbMsgBusEventReset:
        mTxBusy      = FALSE;
        mDbgTxBusy   = FALSE;
        mDbgRxPosted = FALSE;
        break;

      case EfiUsbMsgSetupPacket:
        UsbLogSetup (&Payload.udr);
        break;

      case EfiUsbMsgEndpointStatusChangedTx:
        if (Payload.utr.EndpointIndex == 1) {
          mReadPos = mTxEnd;
          mTxBusy  = FALSE;
        } else if (Payload.utr.EndpointIndex == DBG_EP) {
          mDbgTxBusy = FALSE;
          if (mPendingReset >= 0) {
            DbgReset ((UINT32)mPendingReset);
          }
        }
        break;

      case EfiUsbMsgEndpointStatusChangedRx:
        if (Payload.utr.EndpointIndex == DBG_EP) {
          mDbgRxPosted = FALSE;
          if (!mDbgTxBusy) {
            DbgHandle (Payload.utr.BytesTransferred);
          }
        }
        break;

      default:
        break;
    }
  }

  DbgPostRx ();
  UsbLogKick ();
}

STATIC
VOID
EFIAPI
UsbLogStart (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS  Status;

  if (mIo != NULL) {
    return;
  }

  Status = gBS->LocateProtocol (&gEfiUsbFunctionIoProtocolGuid, NULL, (VOID **)&mIo);
  if (EFI_ERROR (Status)) {
    mIo = NULL;
    return;
  }

  Status = mIo->ConfigureEnableEndpoints (mIo, &mDeviceInfo);
  if (!EFI_ERROR (Status)) {
    Status = mIo->StartController (mIo);
  }
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UsbLog: start failed - %r\n", Status));
    return;
  }

  gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, UsbLogPoll, NULL, &mPoll);
  gBS->SetTimer (mPoll, TimerPeriodic, USBLOG_POLL_100NS);
  DEBUG ((
    DEBUG_INFO,
    "UsbLog: streaming boot log on %04x:%04x EP 0x81 (debug EP 0x02/0x82)\n",
    USBLOG_VID,
    USBLOG_PID
    ));
}

EFI_STATUS
EFIAPI
UsbLogDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UsbKeyInstall ();
  UsbLogStart (NULL, NULL);
  return EFI_SUCCESS;
}
