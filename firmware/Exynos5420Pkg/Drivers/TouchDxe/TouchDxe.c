/** @file
  Synaptics RMI4 / DSX (s5707) Touchscreen DXE Driver for Samsung
  Galaxy Tab S 8.4 Wi-Fi (SM-T700 / klimtwifi / Exynos 5420).
  Ported from the chagalllte (SM-T805Y) s5700/s5710 driver.

  Hardware wiring verified against board-klimt-input.c, board-klimt-pmic.c,
  gpio-klimt-3g-rev00.h, and live SM-T700 silicon (lcdtype=0x421103,
  dmesg "sec_touchscreen Synaptics RMI4 @0x20"):
    - Power rails : S2MPS11 PMIC @ 0x66 on HSI2C3 (0x12CD0000, GPB2_2/3 SFN 3)
                    LDO24 (0x54) = tsp_3.3v (3.30V = 0xF2)
                    LDO32 (0x5C) = tsp_1.8v (1.80V = 0xD0)
    - Touch I2C   : S3C I2C0 @ 0x12C60000 (GPB3_0/1 SFN 2), 7-bit addr 0x20
    - ATTN GPIO   : GPX1(6) @ 0x13400C24 bit 6 (active-low)
    - TSP_RST     : GPG1(1) @ 0x140000A4 bit 1, output HIGH after rails (klimt only)
    - Coordinates : 0..1599 x 0..2559 (no x/y flips, portrait native)
    - Protocol    : Synaptics RMI4 Page 0 PDT (F01 + F12 8-byte finger records)

  Publishes:
    - EFI_ABSOLUTE_POINTER_PROTOCOL (1600x2560 native touch pointer)
    - EFI_SIMPLE_TEXT_INPUT[_EX]_PROTOCOL + gEfiConsoleInDeviceGuid
      (swipe up/down -> Up/Down, swipe left -> Esc, quick tap -> Enter)

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/ConsoleInDevice.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

//
// Exynos 5420 MMIO addresses (all mapped DEVICE in chagalllteMem.c)
//
#define CMU_CLKGATE_IP_PERIC      0x10020950U
#define I2C0_GATE_BIT             BIT6
#define HSI2C3_GATE_BIT           BIT13

#define EXYNOS5420_GPX1_CON       0x13400C20U
#define EXYNOS5420_GPX1_DAT       0x13400C24U
#define EXYNOS5420_GPX1_PUD       0x13400C28U
#define GPX1_ATTN_BIT             BIT6

#define EXYNOS5420_GPB2_CON       0x140100A0U
#define EXYNOS5420_GPB2_PUD       0x140100A8U
#define EXYNOS5420_GPB3_CON       0x140100C0U
#define EXYNOS5420_GPB3_PUD       0x140100C8U

// HSI2C3 -> S2MPS11 PMIC (0x66)
#define EXYNOS5420_HSI2C3_BASE    0x12CD0000U
#define HSI2C_CTL                 0x00U
#define HSI2C_FIFO_CTL            0x04U
#define HSI2C_TRAILING_CTL        0x08U
#define HSI2C_INT_ENABLE          0x20U
#define HSI2C_FIFO_STATUS         0x30U
#define HSI2C_TX_DATA             0x34U
#define HSI2C_RX_DATA             0x38U
#define HSI2C_CONF                0x40U
#define HSI2C_AUTO_CONFIG         0x44U
#define HSI2C_TIMEOUT             0x48U
#define HSI2C_TRANS_STATUS        0x50U
#define HSI2C_TIMING_FS1          0x60U
#define HSI2C_TIMING_FS2          0x64U
#define HSI2C_TIMING_FS3          0x68U
#define HSI2C_TIMING_SLA          0x6CU
#define HSI2C_ADDR                0x70U

#define S2MPS11_I2C_ADDR          0x66U
#define S2MPS11_REG_ID            0x00U
#define S2MPS11_REG_L24CTRL       0x54U  // tsp_3.3v (3.30V = 0xC0 | 0x32 = 0xF2)
#define S2MPS11_REG_L32CTRL       0x5CU  // tsp_1.8v (1.80V = 0xC0 | 0x10 = 0xD0)
#define S2MPS11_LDO24_3V3_ON      0xF2U
#define S2MPS11_LDO32_1V8_ON      0xD0U

// TSP_RST GPIO: GPG1(1) @ pinctrl_2 block 0x14000000 (klimt only, absent on chagall)
#define EXYNOS5420_GPG1_CON       0x140000A0U
#define EXYNOS5420_GPG1_DAT       0x140000A4U
#define GPG1_TSP_RST_BIT          BIT1

// S3C I2C0 -> Synaptics RMI4 DSX (0x20)
#define EXYNOS5420_I2C0_BASE      0x12C60000U
#define IICCON_OFFSET             0x00U
#define IICSTAT_OFFSET            0x04U
#define IICADD_OFFSET             0x08U
#define IICDS_OFFSET              0x0CU

#define IICCON_ACKEN              BIT7
#define IICCON_TXDIV              BIT6
#define IICCON_IRQEN              BIT5
#define IICCON_IRQPEND            BIT4
#define IICSTAT_MODE_RX           (2U << 6)
#define IICSTAT_MODE_TX           (3U << 6)
#define IICSTAT_START             BIT5
#define IICSTAT_TXRXEN            BIT4
#define IICSTAT_NACK              BIT0

#define SYNAPTICS_I2C_ADDR        0x20U
#define SYNAPTICS_PAGE_SELECT     0xFFU
#define SYNAPTICS_PDT_START       0xE9U
#define SYNAPTICS_PDT_END         0x05U

#define TOUCH_MAX_X               1599U
#define TOUCH_MAX_Y               2559U
#define TOUCH_MAX_Z               255U
#define TOUCH_POLL_100NS          (10 * 10000)  // 10 ms
#define TOUCH_KEY_QUEUE_CAP       32

typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} TOUCH_DEVICE_PATH;

typedef struct {
  LIST_ENTRY               Link;
  EFI_KEY_DATA             KeyData;
  EFI_KEY_NOTIFY_FUNCTION  NotifyFn;
} TOUCH_KEY_NOTIFY;

STATIC TOUCH_DEVICE_PATH  mTouchDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    { 0x54207001, 0x805a, 0x4c68, { 0xb7, 0x01, 0x63, 0x68, 0x61, 0x67, 0x61, 0x6c } }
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

// RMI4 discovered function registers
STATIC UINT8    mF01DataBase    = 0;
STATIC UINT8    mF01CtrlBase    = 0;
STATIC UINT8    mF01QueryBase   = 0;
STATIC UINT8    mF12DataBase    = 0;
STATIC UINT8    mF12QueryBase   = 0;
STATIC UINT8    mF12IntrMask    = 0;
STATIC UINT8    mF12Data1Offset = 0;

// Absolute Pointer state
STATIC EFI_ABSOLUTE_POINTER_MODE      mAbsMode;
STATIC EFI_ABSOLUTE_POINTER_STATE     mAbsState;
STATIC BOOLEAN                        mAbsChanged = FALSE;
STATIC EFI_ABSOLUTE_POINTER_PROTOCOL  mAbsPointer;

// Touch gesture tracking for SimpleTextIn navigation
STATIC BOOLEAN  mFingerDown     = FALSE;
STATIC INT32    mDownX          = 0;
STATIC INT32    mDownY          = 0;
STATIC INT32    mLastX          = 0;
STATIC INT32    mLastY          = 0;
STATIC BOOLEAN  mGestureEmitted = FALSE;

// SimpleTextIn / Ex state
STATIC EFI_INPUT_KEY                      mKeyQueue[TOUCH_KEY_QUEUE_CAP];
STATIC UINTN                              mKeyHead  = 0;
STATIC UINTN                              mKeyTail  = 0;
STATIC UINTN                              mKeyCount = 0;
STATIC LIST_ENTRY                         mKeyNotifyList;
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     mTouchTextIn;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  mTouchTextInEx;
STATIC EFI_EVENT                          mPollEvent = NULL;

//
// ---------------------------------------------------------------------------
// HSI2C3 -> S2MPS11 PMIC Power Rails (tsp_3.3v = LDO24, tsp_1.8v = LDO32)
// ---------------------------------------------------------------------------
//

STATIC
VOID
TouchHsI2c3Init (
  VOID
  )
{
  UINT32  Filter;
  UINT32  Temp0;
  UINT32  Temp1;
  UINT32  Temp2;
  UINT32  Div;
  UINT32  SclL;

  MmioOr32 (CMU_CLKGATE_IP_PERIC, HSI2C3_GATE_BIT);
  MmioAndThenOr32 (EXYNOS5420_GPB2_CON, ~(0xFFU << 8), 0x33U << 8);
  MmioAndThenOr32 (EXYNOS5420_GPB2_PUD, ~(0xFU << 4), 0xFU << 4);

  MmioOr32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, BIT31);
  MmioAnd32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, ~BIT31);

  MmioOr32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CONF, 0x7U << 16);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, BIT0 | BIT3);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRAILING_CTL, 0xFU);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_INT_ENABLE, 0);

  Filter = (MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CONF) >> 16) & 0x7U;
  Temp0  = (66600000U / 400000U) - 8U - (2U * Filter);
  Temp2  = 0;
  for (Div = 0; Div < 256U; Div++) {
    Temp1 = Temp0 / (Div + 1U);
    if (Temp1 < 128U) {
      Temp2 = Temp1 - 2U;
      break;
    }
  }

  SclL = Temp2 / 2U;
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMING_FS1, (SclL << 24) | (SclL << 16) | (SclL << 8));
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMING_FS2, ((SclL / 2U) << 24) | (SclL << 8) | SclL);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMING_FS3, (Div << 16) | Temp2);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMING_SLA, SclL / 2U);
}

STATIC
EFI_STATUS
TouchHsI2c3WriteReg (
  IN UINT8  Addr,
  IN UINT8  Reg,
  IN UINT8  Val
  )
{
  UINT32  Ctl;
  UINT32  Auto;
  UINT32  Fifo;
  UINT32  Trans;
  UINTN   Waited;

  MmioAnd32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMEOUT, ~BIT31);
  MmioWrite32 (
    EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_CTL,
    BIT0 | BIT1 | (0x20U << 16) | (0x20U << 4)
    );

  Ctl  = (MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL) & ~(BIT6 | BIT7)) | BIT7;
  Auto = (MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG) & ~(BIT16 | BIT17 | 0xFFFFU)) | BIT17 | 2U;

  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_ADDR, ((UINT32)Addr & 0x7FU) << 10);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, Ctl);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto | BIT31);

  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TX_DATA, Reg);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TX_DATA, Val);

  for (Waited = 0; Waited < 50000U; Waited++) {
    Fifo  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS);
    Trans = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100U) && (Trans == 0U)) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (1);
  }

  TouchHsI2c3Init ();
  return EFI_TIMEOUT;
}

STATIC
VOID
TouchPowerOn (
  VOID
  )
{
  TouchHsI2c3Init ();
  TouchHsI2c3WriteReg (S2MPS11_I2C_ADDR, S2MPS11_REG_L24CTRL, S2MPS11_LDO24_3V3_ON);
  TouchHsI2c3WriteReg (S2MPS11_I2C_ADDR, S2MPS11_REG_L32CTRL, S2MPS11_LDO32_1V8_ON);

  // TSP_RST GPG1(1) -> output HIGH (board-klimt-input.c synaptics_power:
  // rails ON then gpio_direction_output(GPIO_TSP_RST, 1))
  MmioAnd32 (EXYNOS5420_GPG1_CON, ~(0xFU << 4));
  MmioOr32 (EXYNOS5420_GPG1_CON, (0x1U << 4));
  MmioOr32 (EXYNOS5420_GPG1_DAT, GPG1_TSP_RST_BIT);

  // Configure ATTN GPX1(6) as input, no pull
  MmioAnd32 (EXYNOS5420_GPX1_CON, ~(0xFU << 24));
  MmioAnd32 (EXYNOS5420_GPX1_PUD, ~(0x3U << 12));

  // Synaptics s5707 power-on boot delay
  MicroSecondDelay (150000);
}

//
// ---------------------------------------------------------------------------
// S3C I2C0 Polling Master (0x12C60000, GPB3_0/1 SFN 2)
// ---------------------------------------------------------------------------
//

STATIC
VOID
TouchI2c0Init (
  VOID
  )
{
  MmioOr32 (CMU_CLKGATE_IP_PERIC, I2C0_GATE_BIT);

  // GPB3(0)=SDA, GPB3(1)=SCL -> SFN(2), no internal pull (external 1.8V pull-ups on board)
  MmioAndThenOr32 (EXYNOS5420_GPB3_CON, ~0xFFU, 0x22U);
  MmioAnd32 (EXYNOS5420_GPB3_PUD, ~0xFU);

  // 66.6 MHz / 512 / (1 + 1) = ~65 kHz (rock-solid across all revisions)
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, IICCON_ACKEN | IICCON_TXDIV | IICCON_IRQEN | 1U);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, 0);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICADD_OFFSET, 0);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_MODE_TX | IICSTAT_TXRXEN);
}

STATIC
INTN
TouchI2c0Wait (
  VOID
  )
{
  UINTN  Tries;

  for (Tries = 0; Tries < 20000U; Tries++) {
    if ((MmioRead32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET) & IICCON_IRQPEND) != 0) {
      return ((MmioRead32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET) & IICSTAT_NACK) != 0) ? 1 : 0;
    }

    MicroSecondDelay (1);
  }

  return 2;
}

STATIC
VOID
TouchI2c0Next (
  VOID
  )
{
  MmioAnd32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, ~IICCON_IRQPEND);
}

STATIC
VOID
TouchI2c0Stop (
  IN BOOLEAN  IsRead
  )
{
  MmioWrite32 (
    EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET,
    IICSTAT_TXRXEN | (IsRead ? IICSTAT_MODE_RX : IICSTAT_MODE_TX)
    );
  TouchI2c0Next ();
  MicroSecondDelay (50);
}

STATIC
EFI_STATUS
TouchI2c0Read (
  IN  UINT8  Reg,
  OUT UINT8  *Buf,
  IN  UINTN  Len
  )
{
  UINTN  Index;
  INTN   Ret;

  MmioOr32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, IICCON_ACKEN);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_MODE_TX);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, (SYNAPTICS_I2C_ADDR << 1) | 0U);
  MicroSecondDelay (1);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_TX);

  Ret = TouchI2c0Wait ();
  if (Ret != 0) {
    TouchI2c0Stop (FALSE);
    return EFI_DEVICE_ERROR;
  }

  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, Reg);
  TouchI2c0Next ();
  Ret = TouchI2c0Wait ();
  if (Ret != 0) {
    TouchI2c0Stop (FALSE);
    return EFI_DEVICE_ERROR;
  }

  // Repeated START for RX
  MmioOr32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, IICCON_ACKEN);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_MODE_RX);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, (SYNAPTICS_I2C_ADDR << 1) | 1U);
  MicroSecondDelay (1);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_RX);
  TouchI2c0Next ();

  Ret = TouchI2c0Wait ();
  if (Ret != 0) {
    TouchI2c0Stop (TRUE);
    return EFI_DEVICE_ERROR;
  }

  for (Index = 0; Index < Len; Index++) {
    if (Index == (Len - 1)) {
      MmioAnd32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, ~IICCON_ACKEN);
    }

    TouchI2c0Next ();
    Ret = TouchI2c0Wait ();
    Buf[Index] = (UINT8)MmioRead32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET);
    if ((Ret != 0) && !((Ret == 1) && (Index == (Len - 1)))) {
      TouchI2c0Stop (TRUE);
      return EFI_DEVICE_ERROR;
    }
  }

  TouchI2c0Stop (TRUE);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
TouchI2c0Write (
  IN UINT8        Reg,
  IN CONST UINT8  *Buf,
  IN UINTN        Len
  )
{
  UINTN  Index;
  INTN   Ret;

  MmioOr32 (EXYNOS5420_I2C0_BASE + IICCON_OFFSET, IICCON_ACKEN);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_MODE_TX);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, (SYNAPTICS_I2C_ADDR << 1) | 0U);
  MicroSecondDelay (1);
  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICSTAT_OFFSET, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_TX);

  Ret = TouchI2c0Wait ();
  if (Ret != 0) {
    TouchI2c0Stop (FALSE);
    return EFI_DEVICE_ERROR;
  }

  MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, Reg);
  TouchI2c0Next ();
  Ret = TouchI2c0Wait ();
  if (Ret != 0) {
    TouchI2c0Stop (FALSE);
    return EFI_DEVICE_ERROR;
  }

  for (Index = 0; Index < Len; Index++) {
    MmioWrite32 (EXYNOS5420_I2C0_BASE + IICDS_OFFSET, Buf[Index]);
    TouchI2c0Next ();
    Ret = TouchI2c0Wait ();
    if (Ret != 0) {
      TouchI2c0Stop (FALSE);
      return EFI_DEVICE_ERROR;
    }
  }

  TouchI2c0Stop (FALSE);
  return EFI_SUCCESS;
}

//
// ---------------------------------------------------------------------------
// SimpleTextIn / Ex (Touch Gestures for UEFI Setup & Boot Manager Navigation)
// ---------------------------------------------------------------------------
//

STATIC
VOID
TouchEnqueueKey (
  IN UINT16  ScanCode,
  IN CHAR16  UnicodeChar
  )
{
  EFI_KEY_DATA      KeyData;
  LIST_ENTRY        *Link;
  TOUCH_KEY_NOTIFY  *Entry;

  DEBUG ((
    DEBUG_INFO,
    "TouchDxe: enqueue key Scan=0x%04x Char=0x%04x\n",
    ScanCode,
    UnicodeChar
    ));

  ZeroMem (&KeyData, sizeof (KeyData));
  KeyData.Key.ScanCode    = ScanCode;
  KeyData.Key.UnicodeChar = UnicodeChar;

  for (Link = GetFirstNode (&mKeyNotifyList);
       !IsNull (&mKeyNotifyList, Link);
       Link = GetNextNode (&mKeyNotifyList, Link))
  {
    Entry = BASE_CR (Link, TOUCH_KEY_NOTIFY, Link);
    if ((Entry->NotifyFn != NULL) &&
        ((Entry->KeyData.Key.ScanCode == 0) || (Entry->KeyData.Key.ScanCode == ScanCode)) &&
        ((Entry->KeyData.Key.UnicodeChar == 0) || (Entry->KeyData.Key.UnicodeChar == UnicodeChar)))
    {
      Entry->NotifyFn (&KeyData);
    }
  }

  if (mKeyCount < TOUCH_KEY_QUEUE_CAP) {
    mKeyQueue[mKeyTail].ScanCode    = ScanCode;
    mKeyQueue[mKeyTail].UnicodeChar = UnicodeChar;
    mKeyTail                        = (mKeyTail + 1) % TOUCH_KEY_QUEUE_CAP;
    mKeyCount++;
  }

  if (mTouchTextIn.WaitForKey != NULL) {
    gBS->SignalEvent (mTouchTextIn.WaitForKey);
  }

  if (mTouchTextInEx.WaitForKeyEx != NULL) {
    gBS->SignalEvent (mTouchTextInEx.WaitForKeyEx);
  }
}

STATIC
EFI_STATUS
TouchDequeueKey (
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
  mKeyHead = (mKeyHead + 1) % TOUCH_KEY_QUEUE_CAP;
  mKeyCount--;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
TouchWaitForKey (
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
TouchTextInReset (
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
TouchTextInReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  return TouchDequeueKey (Key);
}

STATIC
EFI_STATUS
EFIAPI
TouchTextInExReset (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  return TouchTextInReset (&mTouchTextIn, ExtendedVerification);
}

STATIC
EFI_STATUS
EFIAPI
TouchTextInExReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  EFI_STATUS  Status;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (KeyData, sizeof (*KeyData));
  Status = TouchDequeueKey (&KeyData->Key);
  if (!EFI_ERROR (Status)) {
    KeyData->KeyState.KeyShiftState  = EFI_SHIFT_STATE_VALID;
    KeyData->KeyState.KeyToggleState = EFI_TOGGLE_STATE_VALID;
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
TouchTextInExSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
TouchTextInExRegisterNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  TOUCH_KEY_NOTIFY  *Entry;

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
TouchTextInExUnregisterNotify (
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
    if (BASE_CR (Link, TOUCH_KEY_NOTIFY, Link) == NotificationHandle) {
      RemoveEntryList (Link);
      FreePool (NotificationHandle);
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

//
// ---------------------------------------------------------------------------
// EFI_ABSOLUTE_POINTER_PROTOCOL
// ---------------------------------------------------------------------------
//

STATIC
EFI_STATUS
EFIAPI
TouchAbsReset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  EFI_TPL  OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  ZeroMem (&mAbsState, sizeof (mAbsState));
  mAbsChanged = FALSE;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
TouchAbsGetState (
  IN     EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN OUT EFI_ABSOLUTE_POINTER_STATE     *State
  )
{
  EFI_TPL  OldTpl;

  if (State == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!mAbsChanged) {
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;
  }

  CopyMem (State, &mAbsState, sizeof (*State));
  mAbsChanged = FALSE;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
TouchAbsWaitForInput (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mAbsChanged) {
    gBS->SignalEvent (Event);
  }
}

//
// ---------------------------------------------------------------------------
// Synaptics RMI4 F01 + F12 Polling & Gesture Engine
// ---------------------------------------------------------------------------
//

STATIC
VOID
TouchHandleContact (
  IN BOOLEAN  Pressed,
  IN UINT32   X,
  IN UINT32   Y,
  IN UINT32   Z
  )
{
  EFI_TPL  OldTpl;
  INT32    Dx;
  INT32    Dy;

  if (X > TOUCH_MAX_X) {
    X = TOUCH_MAX_X;
  }

  if (Y > TOUCH_MAX_Y) {
    Y = TOUCH_MAX_Y;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Pressed) {
    mAbsState.CurrentX      = X;
    mAbsState.CurrentY      = Y;
    mAbsState.CurrentZ      = (Z > TOUCH_MAX_Z) ? TOUCH_MAX_Z : Z;
    mAbsState.ActiveButtons = EFI_ABSP_TouchActive;
  } else {
    mAbsState.CurrentZ      = 0;
    mAbsState.ActiveButtons = 0;
  }

  mAbsChanged = TRUE;
  gBS->RestoreTPL (OldTpl);

  if (mAbsPointer.WaitForInput != NULL) {
    gBS->SignalEvent (mAbsPointer.WaitForInput);
  }

  // Gesture detection for UEFI Setup / Boot Manager navigation
  if (Pressed) {
    if (!mFingerDown) {
      mFingerDown     = TRUE;
      mGestureEmitted = FALSE;
      mDownX          = (INT32)X;
      mDownY          = (INT32)Y;
      mLastX          = (INT32)X;
      mLastY          = (INT32)Y;
      DEBUG ((DEBUG_INFO, "TouchDxe: finger down at (%u, %u) z=%u\n", X, Y, Z));
    } else {
      mLastX = (INT32)X;
      mLastY = (INT32)Y;
      Dx     = mLastX - mDownX;
      Dy     = mLastY - mDownY;

      if (!mGestureEmitted) {
        if ((Dy <= -100) && (-Dy > (Dx >= 0 ? Dx : -Dx))) {
          mGestureEmitted = TRUE;
          TouchEnqueueKey (SCAN_UP, CHAR_NULL);
        } else if ((Dy >= 100) && (Dy > (Dx >= 0 ? Dx : -Dx))) {
          mGestureEmitted = TRUE;
          TouchEnqueueKey (SCAN_DOWN, CHAR_NULL);
        } else if ((Dx <= -140) && (-Dx > (Dy >= 0 ? Dy : -Dy))) {
          mGestureEmitted = TRUE;
          TouchEnqueueKey (SCAN_ESC, CHAR_NULL);
        }
      }
    }
  } else if (mFingerDown) {
    mFingerDown = FALSE;
    Dx          = mLastX - mDownX;
    Dy          = mLastY - mDownY;
    DEBUG ((DEBUG_INFO, "TouchDxe: finger up at (%d, %d)\n", mLastX, mLastY));

    if (!mGestureEmitted && (Dx > -70) && (Dx < 70) && (Dy > -70) && (Dy < 70)) {
      TouchEnqueueKey (SCAN_NULL, CHAR_CARRIAGE_RETURN);
    }
  }
}

STATIC
VOID
EFIAPI
TouchPollCallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT8   F01Data[2];
  UINT8   FingerBuf[16];
  UINTN   Finger;
  UINT8   Type;
  UINT32  RawX;
  UINT32  RawY;
  UINT32  Z;
  BOOLEAN Found;

  // Fast path: only touch I2C when active-low ATTN (GPX1_6) is asserted
  if ((MmioRead32 (EXYNOS5420_GPX1_DAT) & GPX1_ATTN_BIT) != 0) {
    return;
  }

  if (EFI_ERROR (TouchI2c0Read (mF01DataBase, F01Data, sizeof (F01Data)))) {
    return;
  }

  // Re-configure if the touch IC spontaneously reset
  if ((F01Data[0] & BIT7) != 0) {
    UINT8  Cfg = 0x80U;
    TouchI2c0Write (mF01CtrlBase, &Cfg, 1);
  }

  if ((F01Data[1] & mF12IntrMask) == 0) {
    return;
  }

  if (EFI_ERROR (TouchI2c0Read (mF12DataBase + mF12Data1Offset, FingerBuf, sizeof (FingerBuf)))) {
    return;
  }

  // Check finger 0 and finger 1 (8 bytes each: type, x_lsb, x_msb, y_lsb, y_msb, z, wx, wy)
  Found = FALSE;
  for (Finger = 0; Finger < 2; Finger++) {
    UINT8  *Rec = &FingerBuf[Finger * 8];
    Type = Rec[0] & 0x07U;
    RawX = (UINT32)Rec[1] | ((UINT32)Rec[2] << 8);
    RawY = (UINT32)Rec[3] | ((UINT32)Rec[4] << 8);
    Z    = Rec[5];

    if ((Type != 0) && !((RawX == 0xFFFFU) && (RawY == 0xFFFFU))) {
      // board-klimt-input.c: no x/y flips, 1599 x 2559 (portrait native)
      UINT32  X = RawX;
      UINT32  Y = RawY;
      TouchHandleContact (TRUE, X, Y, (Z == 0) ? 1 : Z);
      Found = TRUE;
      break;
    }
  }

  if (!Found && mFingerDown) {
    TouchHandleContact (FALSE, (UINT32)mLastX, (UINT32)mLastY, 0);
  }
}

STATIC
EFI_STATUS
SynapticsRmi4Init (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       Page;
  UINT8       PdtAddr;
  UINT8       Pdt[6];
  UINT8       IntrBit;
  UINT8       Q8[4];
  UINT8       CtrlVal;
  UINT8       ClearBuf[2];
  CHAR8       ProductId[11];

  Page = 0;
  Status = TouchI2c0Write (SYNAPTICS_PAGE_SELECT, &Page, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  IntrBit = 0;
  for (PdtAddr = SYNAPTICS_PDT_START; PdtAddr >= SYNAPTICS_PDT_END; PdtAddr -= 6) {
    Status = TouchI2c0Read (PdtAddr, Pdt, sizeof (Pdt));
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Pdt[5] == 0) {
      break;
    }

    if (Pdt[5] == 0x01) {
      mF01QueryBase = Pdt[0];
      mF01CtrlBase  = Pdt[2];
      mF01DataBase  = Pdt[3];
    } else if (Pdt[5] == 0x12) {
      mF12QueryBase = Pdt[0];
      mF12DataBase  = Pdt[3];
      mF12IntrMask  = (UINT8)(((1U << (Pdt[4] & 0x07U)) - 1U) << IntrBit);
    }

    IntrBit = (UINT8)(IntrBit + (Pdt[4] & 0x07U));
  }

  if ((mF01DataBase == 0) || (mF12DataBase == 0)) {
    return EFI_NOT_FOUND;
  }

  ZeroMem (ProductId, sizeof (ProductId));
  TouchI2c0Read (mF01QueryBase + 11U, (UINT8 *)ProductId, 10);

  ZeroMem (Q8, sizeof (Q8));
  if (!EFI_ERROR (TouchI2c0Read (mF12QueryBase + 8U, Q8, sizeof (Q8)))) {
    mF12Data1Offset = Q8[1] & 0x01U;
  }

  // Set Configured=1, NormalOp=0 in F01 Control0, and enable F12 interrupt
  CtrlVal = 0x80U;
  TouchI2c0Write (mF01CtrlBase, &CtrlVal, 1);
  CtrlVal = 0xFFU;
  TouchI2c0Write (mF01CtrlBase + 1U, &CtrlVal, 1);

  // Clear initial reset ATTN
  TouchI2c0Read (mF01DataBase, ClearBuf, sizeof (ClearBuf));

  DEBUG ((
    DEBUG_INFO,
    "TouchDxe: Synaptics '%a' ready @ I2C0 0x20 (F01=0x%02x/0x%02x F12=0x%02x mask=0x%02x off=%u)\n",
    ProductId,
    mF01DataBase,
    mF01CtrlBase,
    mF12DataBase,
    mF12IntrMask,
    mF12Data1Offset
    ));

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
TouchDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;

  TouchPowerOn ();
  TouchI2c0Init ();

  Status = SynapticsRmi4Init ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "TouchDxe: Synaptics RMI4 init failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  // Configure EFI_ABSOLUTE_POINTER_PROTOCOL (native 1600x2560)
  ZeroMem (&mAbsMode, sizeof (mAbsMode));
  mAbsMode.AbsoluteMaxX = TOUCH_MAX_X;
  mAbsMode.AbsoluteMaxY = TOUCH_MAX_Y;
  mAbsMode.AbsoluteMaxZ = TOUCH_MAX_Z;
  mAbsMode.Attributes   = 0;

  mAbsPointer.Reset    = TouchAbsReset;
  mAbsPointer.GetState = TouchAbsGetState;
  mAbsPointer.Mode     = &mAbsMode;

  gBS->CreateEvent (
         EVT_NOTIFY_WAIT,
         TPL_NOTIFY,
         TouchAbsWaitForInput,
         NULL,
         &mAbsPointer.WaitForInput
         );

  // Configure touch-gesture SimpleTextIn / SimpleTextInEx
  InitializeListHead (&mKeyNotifyList);
  mTouchTextIn.Reset                 = TouchTextInReset;
  mTouchTextIn.ReadKeyStroke         = TouchTextInReadKeyStroke;
  mTouchTextInEx.Reset               = TouchTextInExReset;
  mTouchTextInEx.ReadKeyStrokeEx     = TouchTextInExReadKeyStroke;
  mTouchTextInEx.SetState            = TouchTextInExSetState;
  mTouchTextInEx.RegisterKeyNotify   = TouchTextInExRegisterNotify;
  mTouchTextInEx.UnregisterKeyNotify = TouchTextInExUnregisterNotify;

  gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, TouchWaitForKey, NULL, &mTouchTextIn.WaitForKey);
  gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, TouchWaitForKey, NULL, &mTouchTextInEx.WaitForKeyEx);

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mTouchDevicePath,
                  &gEfiAbsolutePointerProtocolGuid,
                  &mAbsPointer,
                  &gEfiSimpleTextInProtocolGuid,
                  &mTouchTextIn,
                  &gEfiSimpleTextInputExProtocolGuid,
                  &mTouchTextInEx,
                  &gEfiConsoleInDeviceGuid,
                  NULL,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "TouchDxe: Failed to install protocols: %r\n", Status));
    return Status;
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  TouchPollCallback,
                  NULL,
                  &mPollEvent
                  );
  if (!EFI_ERROR (Status)) {
    gBS->SetTimer (mPollEvent, TimerPeriodic, TOUCH_POLL_100NS);
  }

  return EFI_SUCCESS;
}
