/** @file
  Standalone 50ms Timer-Polled GPIO Keypad Driver for Samsung Galaxy Tab S 10.5 LTE
  (SM-T805Y / chagalllte / Exynos 5420).

  Verified active-low GPIO pinout (Wake-up GPIO base 0x13400000):
    - Volume Up   : GPX0_2 -> MmioRead32(0x13400C04) & BIT2 == 0 -> SCAN_UP
    - Volume Down : GPX0_3 -> MmioRead32(0x13400C04) & BIT3 == 0 -> SCAN_DOWN
    - Home Button : GPX0_5 -> MmioRead32(0x13400C04) & BIT5 == 0 -> CHAR_CARRIAGE_RETURN
    - Power Button: GPX2_2 -> MmioRead32(0x13400C44) & BIT2 == 0 -> SCAN_ESC

  Produces EFI_SIMPLE_TEXT_INPUT_PROTOCOL, EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL,
  and EFI_DEVICE_PATH_PROTOCOL for automatic binding by ConPlatformDxe/ConSplitterDxe.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/ConsoleInDevice.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

//
// Exynos 5420 Wake-up GPIO Data Register Offsets (base 0x13400000)
//
#define EXYNOS5420_GPX0DAT_OFFSET    0x0C04
#define EXYNOS5420_GPX2DAT_OFFSET    0x0C44

#define KEY_POLL_INTERVAL_100NS      (50 * 1000 * 10)  // 50 ms in 100ns units
#define KEY_REPEAT_INITIAL_TICKS     10                // 500 ms before repeat
#define KEY_REPEAT_RATE_TICKS        3                 // 150 ms repeat interval
#define KEY_QUEUE_CAPACITY           32

typedef struct {
  UINT32           RegOffset;
  UINT32           BitMask;
  UINT16           ScanCode;
  CHAR16           UnicodeChar;
  BOOLEAN          WasPressed;
  UINT32           HoldTicks;
} KEYPAD_BUTTON_STATE;

typedef struct {
  LIST_ENTRY                   Link;
  EFI_KEY_DATA                 KeyData;
  EFI_KEY_NOTIFY_FUNCTION      KeyNotificationFn;
} KEYPAD_NOTIFY_ENTRY;

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          KeypadNode;
  EFI_DEVICE_PATH_PROTOCOL    End;
} KEYPAD_DEVICE_PATH;
#pragma pack()

STATIC KEYPAD_DEVICE_PATH  mKeypadDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    { 0x5420ab01, 0x805a, 0x4c68, { 0x9c, 0x20, 0x13, 0x40, 0x0c, 0x04, 0x0c, 0x44 } }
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

STATIC KEYPAD_BUTTON_STATE  mButtons[] = {
  { EXYNOS5420_GPX0DAT_OFFSET, BIT2, SCAN_UP,   CHAR_NULL,            FALSE, 0 }, // Volume Up
  { EXYNOS5420_GPX0DAT_OFFSET, BIT3, SCAN_DOWN, CHAR_NULL,            FALSE, 0 }, // Volume Down
  { EXYNOS5420_GPX0DAT_OFFSET, BIT5, SCAN_NULL, CHAR_CARRIAGE_RETURN, FALSE, 0 }, // Home (Enter)
  { EXYNOS5420_GPX2DAT_OFFSET, BIT2, SCAN_ESC,  CHAR_NULL,            FALSE, 0 }  // Power (Back/Esc)
};

STATIC EFI_INPUT_KEY  mKeyQueue[KEY_QUEUE_CAPACITY];
STATIC UINTN          mQueueHead  = 0;
STATIC UINTN          mQueueTail  = 0;
STATIC UINTN          mQueueCount = 0;
STATIC EFI_EVENT      mPollTimerEvent = NULL;
STATIC EFI_HANDLE     mKeypadHandle   = NULL;
STATIC LIST_ENTRY     mNotifyList;

STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     mSimpleTextIn;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  mSimpleTextInEx;

STATIC
BOOLEAN
IsKeyMatch (
  IN EFI_KEY_DATA  *Registered,
  IN EFI_KEY_DATA  *Input
  )
{
  if ((Registered->Key.ScanCode != 0) &&
      (Registered->Key.ScanCode != Input->Key.ScanCode))
  {
    return FALSE;
  }

  if ((Registered->Key.UnicodeChar != 0) &&
      (Registered->Key.UnicodeChar != Input->Key.UnicodeChar))
  {
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
EnqueueKey (
  IN UINT16  ScanCode,
  IN CHAR16  UnicodeChar
  )
{
  EFI_KEY_DATA         KeyData;
  LIST_ENTRY           *Link;
  KEYPAD_NOTIFY_ENTRY  *Entry;

  ZeroMem (&KeyData, sizeof (KeyData));
  KeyData.Key.ScanCode            = ScanCode;
  KeyData.Key.UnicodeChar         = UnicodeChar;
  KeyData.KeyState.KeyShiftState  = EFI_SHIFT_STATE_VALID;
  KeyData.KeyState.KeyToggleState = 0;

  // Dispatch any registered SimpleTextInEx callbacks
  for (Link = GetFirstNode (&mNotifyList);
       !IsNull (&mNotifyList, Link);
       Link = GetNextNode (&mNotifyList, Link))
  {
    Entry = BASE_CR (Link, KEYPAD_NOTIFY_ENTRY, Link);
    if ((Entry->KeyNotificationFn != NULL) && IsKeyMatch (&Entry->KeyData, &KeyData)) {
      Entry->KeyNotificationFn (&KeyData);
    }
  }

  if (mQueueCount < KEY_QUEUE_CAPACITY) {
    mKeyQueue[mQueueTail].ScanCode    = ScanCode;
    mKeyQueue[mQueueTail].UnicodeChar = UnicodeChar;
    mQueueTail                        = (mQueueTail + 1) % KEY_QUEUE_CAPACITY;
    mQueueCount++;
  }

  if (mSimpleTextIn.WaitForKey != NULL) {
    gBS->SignalEvent (mSimpleTextIn.WaitForKey);
  }

  if (mSimpleTextInEx.WaitForKeyEx != NULL) {
    gBS->SignalEvent (mSimpleTextInEx.WaitForKeyEx);
  }
}

STATIC
EFI_STATUS
DequeueKey (
  OUT EFI_INPUT_KEY  *Key
  )
{
  EFI_TPL  OldTpl;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (mQueueCount == 0) {
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;
  }

  *Key        = mKeyQueue[mQueueHead];
  mQueueHead  = (mQueueHead + 1) % KEY_QUEUE_CAPACITY;
  mQueueCount--;
  gBS->RestoreTPL (OldTpl);

  return EFI_SUCCESS;
}

/**
  50ms Timer Callback: Poll GPX0DAT and GPX2DAT for active-low button presses.
**/
STATIC
VOID
EFIAPI
KeypadPollTimerCallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN    GpioBase;
  UINTN    Index;
  UINT32   RegVal;
  UINT32   Gpx0Dat;
  UINT32   Gpx2Dat;
  BOOLEAN  IsPressed;

  GpioBase = FixedPcdGet32 (PcdWakeupGpioBaseAddress);

  // Log raw GPIO state every ~2s (40 polls) for bring-up diagnostics
  // (brought-up issue: Vol+ (GPX0_2) / Vol- (GPX0_3) reported dead on
  // SM-T700 while Home (GPX0_5) and Power (GPX2_2) work).
  {
    STATIC UINT32  PollCount = 0;

    if ((PollCount++ % 40U) == 0U && PollCount <= 10U) {   // gate: first 10 dumps only
      Gpx0Dat = MmioRead32 (GpioBase + 0x0C04U);
      Gpx2Dat = MmioRead32 (GpioBase + 0x0C44U);
      DEBUG ((
        DEBUG_INFO,
        "KeypadDxe: raw GPX0DAT=0x%08x GPX2DAT=0x%08x (vol=0x%x home=0x%x pwr=0x%x)\n",
        Gpx0Dat,
        Gpx2Dat,
        (Gpx0Dat >> 2) & 0x3U,
        (Gpx0Dat >> 5) & 0x1U,
        (Gpx2Dat >> 2) & 0x1U
        ));
    }
  }

  for (Index = 0; Index < ARRAY_SIZE (mButtons); Index++) {
    RegVal    = MmioRead32 (GpioBase + mButtons[Index].RegOffset);
    IsPressed = ((RegVal & mButtons[Index].BitMask) == 0);

    if (IsPressed) {
      if (!mButtons[Index].WasPressed) {
        mButtons[Index].WasPressed = TRUE;
        mButtons[Index].HoldTicks  = 0;
        DEBUG ((
          DEBUG_VERBOSE,
          "KeypadDxe: Press btn[%u] reg=0x%08x scan=0x%x ch=0x%x\n",
          (UINT32)Index,
          RegVal,
          mButtons[Index].ScanCode,
          mButtons[Index].UnicodeChar
          ));
        EnqueueKey (mButtons[Index].ScanCode, mButtons[Index].UnicodeChar);
      } else {
        mButtons[Index].HoldTicks++;
        if ((mButtons[Index].HoldTicks >= KEY_REPEAT_INITIAL_TICKS) &&
            (((mButtons[Index].HoldTicks - KEY_REPEAT_INITIAL_TICKS) % KEY_REPEAT_RATE_TICKS) == 0))
        {
          EnqueueKey (mButtons[Index].ScanCode, mButtons[Index].UnicodeChar);
        }
      }
    } else {
      mButtons[Index].WasPressed = FALSE;
      mButtons[Index].HoldTicks  = 0;
    }
  }
}

STATIC
VOID
EFIAPI
KeypadWaitForKeyNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mQueueCount > 0) {
    gBS->SignalEvent (Event);
  }
}

//
// EFI_SIMPLE_TEXT_INPUT_PROTOCOL Implementation
//

EFI_STATUS
EFIAPI
KeypadReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  EFI_TPL  OldTpl;

  OldTpl      = gBS->RaiseTPL (TPL_NOTIFY);
  mQueueHead  = 0;
  mQueueTail  = 0;
  mQueueCount = 0;
  gBS->RestoreTPL (OldTpl);

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  return DequeueKey (Key);
}

//
// EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL Implementation
//

EFI_STATUS
EFIAPI
KeypadResetEx (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  return KeypadReset (&mSimpleTextIn, ExtendedVerification);
}

EFI_STATUS
EFIAPI
KeypadReadKeyStrokeEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  EFI_STATUS  Status;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (KeyData, sizeof (EFI_KEY_DATA));
  Status = DequeueKey (&KeyData->Key);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  KeyData->KeyState.KeyShiftState  = EFI_SHIFT_STATE_VALID;
  KeyData->KeyState.KeyToggleState = EFI_TOGGLE_STATE_VALID;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  if (KeyToggleState == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadRegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  KEYPAD_NOTIFY_ENTRY  *Entry;
  EFI_TPL              OldTpl;

  if ((KeyData == NULL) || (KeyNotificationFunction == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Entry = AllocateZeroPool (sizeof (KEYPAD_NOTIFY_ENTRY));
  if (Entry == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (&Entry->KeyData, KeyData, sizeof (EFI_KEY_DATA));
  Entry->KeyNotificationFn = KeyNotificationFunction;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  InsertTailList (&mNotifyList, &Entry->Link);
  gBS->RestoreTPL (OldTpl);

  *NotifyHandle = (VOID *)Entry;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadUnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  LIST_ENTRY           *Link;
  KEYPAD_NOTIFY_ENTRY  *Entry;
  EFI_TPL              OldTpl;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  for (Link = GetFirstNode (&mNotifyList);
       !IsNull (&mNotifyList, Link);
       Link = GetNextNode (&mNotifyList, Link))
  {
    Entry = BASE_CR (Link, KEYPAD_NOTIFY_ENTRY, Link);
    if ((VOID *)Entry == NotificationHandle) {
      RemoveEntryList (Link);
      gBS->RestoreTPL (OldTpl);
      FreePool (Entry);
      return EFI_SUCCESS;
    }
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_INVALID_PARAMETER;
}

STATIC
VOID
EFIAPI
KeypadOnEndOfDxe (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  gBS->CloseEvent (Event);
  if (mKeypadHandle != NULL) {
    // Bind KeypadDxe into ConSplitterDxe before BdsDxe starts the boot countdown
    // so Power (SCAN_ESC) works at "Press ESCAPE for boot options".
    gBS->ConnectController (mKeypadHandle, NULL, NULL, TRUE);
  }
}

/**
  Driver Entry Point: Start 50ms GPIO keypad polling timer and install protocols.
**/
EFI_STATUS
EFIAPI
KeypadDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   EndOfDxeEvent;
  UINTN       GpioBase;

  InitializeListHead (&mNotifyList);

  //
  // Configure the four button pins as PULLED-UP inputs. The buttons are
  // active-low switches; without pull-ups the pins float LOW and the
  // driver sees them permanently "pressed" -> no edge events ever
  // (build-004 log: GPX0DAT=0x2E, Vol+/- reading 0 while Home/Power read 1).
  // Exynos PUD encoding: 00 none, 01 pull-down, 10 pull-up.
  //
  GpioBase = FixedPcdGet32 (PcdWakeupGpioBaseAddress);
  MmioAnd32 (GpioBase + 0x0C00U, ~((0xFU << 8) | (0xFU << 12) | (0xFU << 20)));   // GPX0_2/3/5 input
  MmioAnd32 (GpioBase + 0x0C40U, ~(0xFU << 8));                                     // GPX2_2 input
  MmioAndThenOr32 (
    GpioBase + 0x0C08U,
    ~((0x3U << 4) | (0x3U << 6) | (0x3U << 10)),
    (0x2U << 4) | (0x2U << 6) | (0x2U << 10)
    );                                                                              // GPX0_2/3/5 pull-up
  MmioAndThenOr32 (GpioBase + 0x0C48U, ~(0x3U << 6), (0x2U << 6));                 // GPX2_2 pull-up

  mSimpleTextIn.Reset         = KeypadReset;
  mSimpleTextIn.ReadKeyStroke = KeypadReadKeyStroke;

  mSimpleTextInEx.Reset               = KeypadResetEx;
  mSimpleTextInEx.ReadKeyStrokeEx     = KeypadReadKeyStrokeEx;
  mSimpleTextInEx.SetState            = KeypadSetState;
  mSimpleTextInEx.RegisterKeyNotify   = KeypadRegisterKeyNotify;
  mSimpleTextInEx.UnregisterKeyNotify = KeypadUnregisterKeyNotify;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  KeypadWaitForKeyNotify,
                  NULL,
                  &mSimpleTextIn.WaitForKey
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  KeypadWaitForKeyNotify,
                  NULL,
                  &mSimpleTextInEx.WaitForKeyEx
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  KeypadPollTimerCallback,
                  NULL,
                  &mPollTimerEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->SetTimer (
                  mPollTimerEvent,
                  TimerPeriodic,
                  KEY_POLL_INTERVAL_100NS
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mKeypadHandle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mKeypadHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mKeypadDevicePath,
                  &gEfiConsoleInDeviceGuid,
                  NULL,
                  &gEfiSimpleTextInProtocolGuid,
                  &mSimpleTextIn,
                  &gEfiSimpleTextInputExProtocolGuid,
                  &mSimpleTextInEx,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "KeypadDxe: Failed to install protocols: %r\n", Status));
    return Status;
  }

  gBS->CreateEventEx (
         EVT_NOTIFY_SIGNAL,
         TPL_CALLBACK,
         KeypadOnEndOfDxe,
         NULL,
         &gEfiEndOfDxeEventGroupGuid,
         &EndOfDxeEvent
         );

  DEBUG ((DEBUG_INFO, "KeypadDxe: Initialized 50ms GPIO keypad (GPX0_2/3/5, GPX2_2)\n"));
  return EFI_SUCCESS;
}
