/** @file
  SM-T700 RTC, stage A. Only LibRtcInitialize uses physical addresses.
  The calendar is read in its native wall-clock convention. No setting of
  calendar, alarms, oscillator or power policy. See docs/equipe/codex/R4b.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/RtPropertiesTable.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimeBaseLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>
#include <ExynosLogRing.h>

#define RTC_ADDRESS  0x06U
#define RTC_CTRL     0x00U
#define RTC_UPDATE   0x02U
#define RTC_SEC      0x04U
#define RUDR         BIT0
#define TCON         BIT2
#define WUDR         BIT4

// Immutable after DXE. No pointer into boot memory survives in the anchor.
STATIC UINT64  mTicks;
STATIC UINT64  mFrequency;
STATIC UINT32  mDiagTrans;
STATIC UINT32  mDiagFifo;
STATIC UINTN   mEpoch;
STATIC BOOLEAN mValid;

typedef struct {
  UINT8     Ctrl;
  UINT8     Update;
  UINT8     Raw[7];
  EFI_TIME  Time;
  UINT64    Ticks;
} RTC_SAMPLE;

//
// DXE only. Adapted from Drivers/CpuFreqDxe/CpuFreqDxe.c:58-174.
// Its helpers are STATIC and its error recovery resets the PMIC bus.
// Use the same polling sequence, without SW_RST or PMIC 0x66 access.
//
#define HSI2C3                0x12CD0000U
#define HSI2C_CTL             (HSI2C3 + 0x00)
#define HSI2C_FIFO_CTL        (HSI2C3 + 0x04)
#define HSI2C_TRAILING_CTL    (HSI2C3 + 0x08)
#define HSI2C_INT_ENABLE      (HSI2C3 + 0x20)
#define HSI2C_FIFO_STATUS     (HSI2C3 + 0x30)
#define HSI2C_TX_DATA         (HSI2C3 + 0x34)
#define HSI2C_RX_DATA         (HSI2C3 + 0x38)
#define HSI2C_CONF            (HSI2C3 + 0x40)
#define HSI2C_AUTO_CONFIG     (HSI2C3 + 0x44)
#define HSI2C_TIMEOUT         (HSI2C3 + 0x48)
#define HSI2C_TRANS_STATUS    (HSI2C3 + 0x50)
#define HSI2C_TIMING_FS1      (HSI2C3 + 0x60)
#define HSI2C_TIMING_FS2      (HSI2C3 + 0x64)
#define HSI2C_TIMING_FS3      (HSI2C3 + 0x68)
#define HSI2C_TIMING_SLA      (HSI2C3 + 0x6C)
#define HSI2C_ADDR            (HSI2C3 + 0x70)
#define FIFO_EMPTY            0x01000100U
#define CLK_GATE_IP_PERIC     0x10020950U
#define GPB2_CON              0x140100A0U
#define GPB2_PUD              0x140100A8U

STATIC
EFI_STATUS
PrepareBus (VOID)
{
  UINT32  Cycle;
  UINT32  Low;
  UINTN   Poll;

  MmioOr32 (CLK_GATE_IP_PERIC, BIT13);
  if ((MmioRead32 (CLK_GATE_IP_PERIC) & BIT13) == 0) {
    return EFI_DEVICE_ERROR;
  }

  // Never take over a busy bus (MASTER_BUSY bit17 / SLAVE_BUSY bit16).
  // v6O on hardware: a whole-register "== 0" test failed after CpuFreqDxe
  // (sticky done/status bits). Wait up to ~10 ms for the busy bits only,
  // then flush both FIFOs (Linux exynos5-hsi2c: TX reset bit3, RX reset bit2).
  for (Poll = 0; Poll < 10000U; ++Poll) {
    mDiagTrans = MmioRead32 (HSI2C_TRANS_STATUS);
    mDiagFifo  = MmioRead32 (HSI2C_FIFO_STATUS);
    if ((mDiagTrans & (BIT16 | BIT17)) == 0) {
      break;
    }
    MicroSecondDelay (1);
  }
  if ((mDiagTrans & (BIT16 | BIT17)) != 0) {
    return EFI_NOT_READY;
  }
  MmioWrite32 (HSI2C_FIFO_CTL, BIT2 | BIT3);
  MicroSecondDelay (1);

  MmioAndThenOr32 (GPB2_CON, ~(0xFFU << 8), 0x33U << 8);
  MmioAndThenOr32 (GPB2_PUD, ~(0xFU << 4), 0xFU << 4);
  MmioWrite32 (HSI2C_INT_ENABLE, 0);
  MmioWrite32 (HSI2C_CTL, BIT0 | BIT3);
  MmioWrite32 (HSI2C_TRAILING_CTL, 0xFU);
  MmioOr32 (HSI2C_CONF, 7U << 16);
  // CpuFreqDxe at 66.6 MHz, 400 kHz, filter 7: first fitting divider = 1.
  Cycle = ((66600000U / 400000U) - 8U - 2U * 7U) / 2U - 2U;
  Low   = Cycle / 2U;
  MmioWrite32 (HSI2C_TIMING_FS1, (Low << 24) | (Low << 16) | (Low << 8));
  MmioWrite32 (HSI2C_TIMING_FS2, ((Low / 2U) << 24) | (Low << 8) | Low);
  MmioWrite32 (HSI2C_TIMING_FS3, BIT16 | Cycle);
  MmioWrite32 (HSI2C_TIMING_SLA, Low / 2U);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
HsI2c3XferMsg (BOOLEAN Read, BOOLEAN Stop, UINT8 *Data, UINTN Length)
{
  UINT32  Auto;
  UINT32  Fifo;
  UINT32  Trans;
  UINTN   Index;
  UINTN   Poll;
  UINT64  Start;

  MmioAnd32 (HSI2C_TIMEOUT, ~BIT31);
  MmioWrite32 (HSI2C_FIFO_CTL, BIT0 | BIT1 | (0x20U << 16) | (0x20U << 4));
  Auto = MmioRead32 (HSI2C_AUTO_CONFIG) & ~(BIT31 | BIT16 | BIT17 | 0xFFFFU);
  Auto |= (Read ? BIT16 : 0U) | (Stop ? BIT17 : 0U) | (UINT32)Length;
  MmioWrite32 (HSI2C_ADDR, RTC_ADDRESS << 10);
  MmioAndThenOr32 (HSI2C_CTL, ~(BIT6 | BIT7), Read ? BIT6 : BIT7);
  MmioWrite32 (HSI2C_AUTO_CONFIG, Auto);
  Start = GetPerformanceCounter ();
  MmioWrite32 (HSI2C_AUTO_CONFIG, Auto | BIT31);

  // Bound even a stalled counter. Drain RX, then wait for the final STOP.
  Index = 0;
  for (Poll = 0; Poll < 100000U; ++Poll) {
    Fifo  = MmioRead32 (HSI2C_FIFO_STATUS);
    Trans = MmioRead32 (HSI2C_TRANS_STATUS);
    if ((Trans & (BIT1 | BIT2 | BIT3 | BIT4)) != 0) {
      return EFI_DEVICE_ERROR;
    }

    if (Index < Length) {
      if (Read && ((Fifo & BIT24) == 0)) {
        Data[Index++] = (UINT8)MmioRead32 (HSI2C_RX_DATA);
      } else if (!Read && ((Fifo & 0x7FU) < 64U)) {
        MmioWrite32 (HSI2C_TX_DATA, Data[Index++]);
      }
    } else if ((Fifo == FIFO_EMPTY) &&
               (((Trans & (BIT16 | BIT17)) == 0) || (!Stop && ((Trans & BIT16) == 0)))) {
      // Done once the FIFO is drained and the master released the bus
      // (or, without STOP, holds it for the repeated START). Done bit0 ignored.
      return EFI_SUCCESS;
    }

    if ((GetPerformanceCounter () - Start) >= 48000U) {
      break;
    }
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
ReadRtc (UINT8 Register, UINT8 *Data, UINTN Length)
{
  EFI_STATUS Status;

  Status = HsI2c3XferMsg (FALSE, FALSE, &Register, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return HsI2c3XferMsg (TRUE, TRUE, Data, Length);
}

// rtc-sec.c:64-99. 00 0D 53 01 0D 0C 1A = Sunday 2026-12-13 19:13:00.
STATIC
EFI_STATUS
DecodeCalendar (CONST UINT8 *Raw, EFI_TIME *Time)
{
  ZeroMem (Time, sizeof (*Time));
  Time->TimeZone = EFI_UNSPECIFIED_TIMEZONE;
  Time->Second   = Raw[0] & 0x7F;
  Time->Minute   = Raw[1] & 0x7F;
  Time->Hour     = Raw[2] & 0x1F;
  Time->Day      = Raw[4] & 0x1F;
  Time->Month    = Raw[5] & 0x0F;
  Time->Year     = 2000U + (Raw[6] & 0x7F);
  if ((Time->Year > 2099) || (Time->Day == 0) || !IsTimeValid (Time) ||
      ((Raw[3] & 0x7F) != (1U << EfiTimeToWday (Time)))) {
    return EFI_COMPROMISED_DATA;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Capture (RTC_SAMPLE *Sample)
{
  EFI_STATUS Status;
  UINT8      Command[2];
  UINTN      Poll;
  UINT64     Elapsed;

  Status = ReadRtc (RTC_CTRL, &Sample->Ctrl, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadRtc (RTC_UPDATE, &Sample->Update, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Require Samsung binary 24 h, TCON clear and no update in progress.
  if (((Sample->Ctrl & 3U) != BIT1) ||
      ((Sample->Update & (WUDR | TCON | RUDR)) != 0)) {
    return EFI_NOT_READY;
  }

  Command[0] = RTC_UPDATE;
  Command[1] = Sample->Update | RUDR;
  Status = HsI2c3XferMsg (FALSE, TRUE, Command, sizeof (Command));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Sample->Ticks = GetPerformanceCounter ();
  for (Poll = 0; Poll < 100000U; ++Poll) {
    Elapsed = GetPerformanceCounter () - Sample->Ticks;
    if (Elapsed >= 24000U) {
      break;
    }
  }

  if (Poll == 100000U) {
    return EFI_TIMEOUT;
  }

  Status = ReadRtc (RTC_UPDATE, &Sample->Update, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Sample->Update != (UINT8)(Command[1] & ~RUDR)) {
    return EFI_NOT_READY;
  }

  Status = ReadRtc (RTC_SEC, Sample->Raw, sizeof (Sample->Raw));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return DecodeCalendar (Sample->Raw, &Sample->Time);
}

// chagallmin binds DebugLibNull and SerialPortLibNull for runtime drivers.
// Mirror only this DXE diagnostic to the physical boot ring, even in RELEASE.
STATIC
VOID
BootLog (CONST CHAR8 *Line)
{
  DEBUG ((DEBUG_INFO, "%a", Line));
  LogRingAppend ((CONST UINT8 *)Line, AsciiStrLen (Line));
}

STATIC
VOID
ReportSample (RTC_SAMPLE *Sample, EFI_STATUS Status, UINTN Attempt)
{
  CHAR8    Line[192];
  CHAR8    Raw[32];
  UINT8    *R;
  EFI_TIME *T;

  R = Sample->Raw;
  T = &Sample->Time;
  AsciiSPrint (Raw, sizeof (Raw), "%02x %02x %02x %02x %02x %02x %02x",
               R[0], R[1], R[2], R[3], R[4], R[5], R[6]);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Line, sizeof (Line),
                 "RTC PMIC: sample %u failed %r (CTRL=%02x UPDATE=%02x raw %a TS=%08x FS=%08x)\n",
                 (UINT32)Attempt, Status, Sample->Ctrl, Sample->Update, Raw,
                 mDiagTrans, mDiagFifo);
  } else {
    AsciiSPrint (Line, sizeof (Line),
                 "RTC PMIC: %04u-%02u-%02u %02u:%02u:%02u (raw %a)\n",
                 T->Year, T->Month, T->Day, T->Hour, T->Minute, T->Second, Raw);
  }

  BootLog (Line);
}

// Stage A has no persistent setter or wake alarms. Publish this at DXE time.
STATIC EFI_RT_PROPERTIES_TABLE mProperties = {
  EFI_RT_PROPERTIES_TABLE_VERSION,
  sizeof (EFI_RT_PROPERTIES_TABLE),
  EFI_RT_SUPPORTED_GET_TIME | EFI_RT_SUPPORTED_GET_VARIABLE |
  EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME | EFI_RT_SUPPORTED_SET_VARIABLE |
  EFI_RT_SUPPORTED_SET_VIRTUAL_ADDRESS_MAP | EFI_RT_SUPPORTED_CONVERT_POINTER |
  EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT | EFI_RT_SUPPORTED_RESET_SYSTEM |
  EFI_RT_SUPPORTED_UPDATE_CAPSULE | EFI_RT_SUPPORTED_QUERY_CAPSULE_CAPABILITIES |
  EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO
};

STATIC
VOID
PublishCapabilities (EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_CONFIGURATION_TABLE *Entry;
  EFI_RT_PROPERTIES_TABLE  *Old;
  UINTN                    Index;
  EFI_STATUS               Status;

  // Preserve any tighter platform restrictions.
  for (Index = 0; Index < SystemTable->NumberOfTableEntries; ++Index) {
    Entry = &SystemTable->ConfigurationTable[Index];
    if (CompareGuid (&Entry->VendorGuid, &gEfiRtPropertiesTableGuid)) {
      Old = Entry->VendorTable;
      if ((Old == NULL) || (Old->Version != mProperties.Version) ||
          (Old->Length != sizeof (mProperties))) {
        BootLog ("RTC PMIC: unexpected RT properties table\n");
        return;
      }

      mProperties.RuntimeServicesSupported &= Old->RuntimeServicesSupported;
      break;
    }
  }

  Status = gBS->InstallConfigurationTable (&gEfiRtPropertiesTableGuid, &mProperties);
  if (EFI_ERROR (Status)) {
    BootLog ("RTC PMIC: cannot publish RT properties\n");
  }
}

EFI_STATUS
EFIAPI
LibRtcInitialize (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  EFI_TPL    OldTpl;
  RTC_SAMPLE First;
  RTC_SAMPLE Second;
  RTC_SAMPLE *Last;
  UINTN      Epoch;
  UINTN      Attempt;

  (VOID)ImageHandle;
  if (EfiAtRuntime ()) {
    return EFI_UNSUPPORTED;
  }

  ZeroMem (&First, sizeof (First));
  ZeroMem (&Second, sizeof (Second));
  Last = &First;
  Attempt = 0;
  mValid = FALSE;
  mFrequency = GetPerformanceCounterProperties (NULL, NULL);
  Status = EFI_UNSUPPORTED;
  if (mFrequency == 24000000U) {
    // Synchronous DXE entry points on the BSP. Block notification callbacks
    // for the whole pair, including the register-index / repeated START gap.
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    Status = PrepareBus ();
    if (!EFI_ERROR (Status)) {
      Attempt = 1;
      Status = Capture (&First);
    }

    if (!EFI_ERROR (Status)) {
      Attempt = 2;
      Last = &Second;
      Status = Capture (&Second);
    }

    gBS->RestoreTPL (OldTpl);
  }

  if (!EFI_ERROR (Status)) {
    Epoch = EfiTimeToEpoch (&First.Time);
    mEpoch = EfiTimeToEpoch (&Second.Time);
    mTicks = Second.Ticks;
    if ((mTicks <= First.Ticks) || (mTicks - First.Ticks >= mFrequency) ||
        (First.Ctrl != Second.Ctrl) || (First.Update != Second.Update) ||
        (mEpoch < Epoch) || (mEpoch - Epoch > 1)) {
      ReportSample (&First, EFI_COMPROMISED_DATA, 1);
      Status = EFI_COMPROMISED_DATA;
    } else {
      mValid = TRUE;
    }
  }

  ReportSample (Last, Status, Attempt);
  PublishCapabilities (SystemTable);
  // Never block installation of the RTC architectural protocol on I2C error.
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibGetTime (OUT EFI_TIME *Time, OUT EFI_TIME_CAPABILITIES *Capabilities OPTIONAL)
{
  UINT64 Now;
  UINT64 Seconds;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (!mValid) {
    return EFI_DEVICE_ERROR;
  }

  Now = GetPerformanceCounter ();
  if (Now < mTicks) {
    return EFI_DEVICE_ERROR;
  }

  Seconds = DivU64x64Remainder (Now - mTicks, mFrequency, NULL);
  // TimeBaseLib stable202408 accepts 2000..2099. Guard UINTN on ARM32.
  if (Seconds > 4102444799ULL - mEpoch) {
    return EFI_DEVICE_ERROR;
  }

  // The EmbeddedPkg wrapper preloads TimeZone and Daylight. Preserve both.
  EpochToEfiTime (mEpoch + (UINTN)Seconds, Time);
  Time->Pad1 = 0;
  Time->Pad2 = 0;
  Time->Nanosecond = 0;
  if (Capabilities != NULL) {
    Capabilities->Resolution = 1;
    Capabilities->Accuracy = 0;
    Capabilities->SetsToZero = FALSE;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibSetTime (IN EFI_TIME *Time)
{
  if ((Time == NULL) || !IsTimeValid (Time)) {
    return EFI_INVALID_PARAMETER;
  }

  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibGetWakeupTime (OUT BOOLEAN *Enabled, OUT BOOLEAN *Pending, OUT EFI_TIME *Time)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibSetWakeupTime (IN BOOLEAN Enabled, OUT EFI_TIME *Time)
{
  return EFI_UNSUPPORTED;
}
