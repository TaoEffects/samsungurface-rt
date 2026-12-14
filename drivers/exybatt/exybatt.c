/** @file
  exybatt : pilote miniclasse batterie Windows RT 8.1 (KMDF 1.13 + battc.sys)
  pour la jauge MAX17050 de la Galaxy Tab S 8.4 (SM-T700, ACPI\EXYN5008).

  Architecture et garanties :
    - STRICTEMENT LECTURE SEULE sur la jauge MAX17050 (0x36) : aucune ecriture
      de registre n'est compilee ni emise.
    - AUCUN acces au chargeur MAX77888 ni a GPB3 (evite le conflit exynosdwc3)
      ni a HSI2C3 (S2MPS11 PMIC).
    - I2C bit-bang open-drain uniquement sur GPB0(3)=SDA et GPB0(4)=SCL dans
      GPIO_B (0x14010000 + 0x60/0x64) : jamais de sortie a l'etat haut, bits
      voisins de GPB0_CON/DAT et registre PUD preserves.
    - Sondage periodique toutes les 10 s a PASSIVE_LEVEL (work item serialise),
      journalisation OsLog toutes les 60 s (SOC, mV, mA, deg C, Status, FullCap).
    - Miniclasse battc.sys en capacite relative (0..10000 -> pourcentage dans
      la barre des taches Windows RT), Rate = BATTERY_UNKNOWN_RATE.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <batclass.h>
#include <wmilib.h>
#include <wmistr.h>
#include "oslog.h"
#include "max17050.h"

#define EXYBATT_POOL_TAG            'taBE'
#define EXYBATT_POLL_INTERVAL_MS    10000u
#define EXYBATT_LOG_EVERY_N_TICKS   6u       // 6 * 10 s = 60 s
#define EXYBATT_I2C_HALF_US         5u       // ~100 kHz standard mode
#define EXYBATT_SCL_STRETCH_US      500u
#define EXYBATT_REL_CAP_MAX         10000u   // 100.00 %
#define EXYBATT_CRITICAL_SOC001     500u     // 5.00 %

typedef struct _EXYBATT_CONTEXT {
  WDFDEVICE              Device;
  PDEVICE_OBJECT         Pdo;
  PDEVICE_OBJECT         Fdo;

  volatile ULONG        *GpioB;
  SIZE_T                 GpioBSize;

  WDFWAITLOCK            I2cLock;
  WDFSPINLOCK            StateLock;
  WDFTIMER               PollTimer;
  WDFWORKITEM            PollWorkItem;

  PVOID                  ClassHandle;
  WMILIB_CONTEXT         WmiLibContext;

  BOOLEAN                HaveSample;
  MAX17050_SAMPLE        Sample;
  ULONG                  BatteryTag;
  ULONG                  PowerState;
  ULONG                  TickCount;
  ULONG                  ConsecutiveErr;

  BOOLEAN                NotifyArmed;
  ULONG                  NotifyPowerState;
  ULONG                  NotifyLowCap;
  ULONG                  NotifyHighCap;
} EXYBATT_CONTEXT, *PEXYBATT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (EXYBATT_CONTEXT, GetBattCtx)

static UNICODE_STRING gRegistryPath;

DRIVER_INITIALIZE                       DriverEntry;
EVT_WDF_DRIVER_UNLOAD                   EvtDriverUnload;
EVT_WDF_DRIVER_DEVICE_ADD               EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE         EvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE         EvtReleaseHardware;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT     EvtSelfManagedIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP  EvtSelfManagedIoCleanup;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS        EvtPreprocessDeviceControl;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS        EvtPreprocessSystemControl;
EVT_WDF_TIMER                           EvtPollTimer;
EVT_WDF_WORKITEM                        EvtPollWorkItem;

static BCLASS_QUERY_TAG_CALLBACK              ExyBattQueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK      ExyBattQueryInformation;
static BCLASS_SET_INFORMATION_CALLBACK        ExyBattSetInformation;
static BCLASS_QUERY_STATUS_CALLBACK           ExyBattQueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK      ExyBattSetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK  ExyBattDisableStatusNotify;

static WMI_QUERY_REGINFO_CALLBACK             ExyBattQueryWmiRegInfo;
static WMI_QUERY_DATABLOCK_CALLBACK           ExyBattQueryWmiDataBlock;

//
// ---------------------------------------------------------------------------
// Bus I2C bit-bang open-drain sur GPB0(3)=SDA, GPB0(4)=SCL (STRICTEMENT RO)
// ---------------------------------------------------------------------------
//

static __inline ULONG
GpbRd (PEXYBATT_CONTEXT Ctx, ULONG Offset)
{
  return READ_REGISTER_ULONG ((volatile ULONG *)((PUCHAR)Ctx->GpioB + Offset));
}

static __inline VOID
GpbWr (PEXYBATT_CONTEXT Ctx, ULONG Offset, ULONG Val)
{
  WRITE_REGISTER_ULONG ((volatile ULONG *)((PUCHAR)Ctx->GpioB + Offset), Val);
}

static __inline VOID
I2cDelay (VOID)
{
  KeStallExecutionProcessor (EXYBATT_I2C_HALF_US);
}

static VOID
PinRelease (PEXYBATT_CONTEXT Ctx, ULONG Pin)
{
  ULONG Shift = Pin * 4u;
  ULONG Con = GpbRd (Ctx, GPB0_CON_OFFSET);
  Con &= ~(0xFu << Shift);                 // 0 = Input (relache en haute Z)
  GpbWr (Ctx, GPB0_CON_OFFSET, Con);
}

static VOID
PinDriveLow (PEXYBATT_CONTEXT Ctx, ULONG Pin)
{
  ULONG Shift = Pin * 4u;
  ULONG Dat = GpbRd (Ctx, GPB0_DAT_OFFSET);
  ULONG Con = GpbRd (Ctx, GPB0_CON_OFFSET);

  Dat &= ~(1u << Pin);                     // DAT=0 avant de passer en sortie
  GpbWr (Ctx, GPB0_DAT_OFFSET, Dat);
  Con = (Con & ~(0xFu << Shift)) | (1u << Shift);  // 1 = Output
  GpbWr (Ctx, GPB0_CON_OFFSET, Con);
}

static __inline BOOLEAN
PinRead (PEXYBATT_CONTEXT Ctx, ULONG Pin)
{
  return ((GpbRd (Ctx, GPB0_DAT_OFFSET) >> Pin) & 1u) != 0;
}

static BOOLEAN
SclReleaseAndWait (PEXYBATT_CONTEXT Ctx)
{
  ULONG Us;

  PinRelease (Ctx, GPB0_SCL_PIN);
  for (Us = 0; Us < EXYBATT_SCL_STRETCH_US; Us++) {
    if (PinRead (Ctx, GPB0_SCL_PIN)) {
      return TRUE;
    }
    KeStallExecutionProcessor (1);
  }
  return FALSE;
}

static VOID
I2cBusRecover (PEXYBATT_CONTEXT Ctx)
{
  ULONG Clk;

  PinRelease (Ctx, GPB0_SDA_PIN);
  if (!SclReleaseAndWait (Ctx)) {
    return;
  }
  for (Clk = 0; Clk < 9u && !PinRead (Ctx, GPB0_SDA_PIN); Clk++) {
    PinDriveLow (Ctx, GPB0_SCL_PIN);
    I2cDelay ();
    if (!SclReleaseAndWait (Ctx)) {
      break;
    }
    I2cDelay ();
  }
  PinDriveLow (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  (VOID)SclReleaseAndWait (Ctx);
  I2cDelay ();
  PinRelease (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
}

static BOOLEAN
I2cStart (PEXYBATT_CONTEXT Ctx)
{
  PinRelease (Ctx, GPB0_SDA_PIN);
  if (!SclReleaseAndWait (Ctx)) {
    return FALSE;
  }
  I2cDelay ();
  if (!PinRead (Ctx, GPB0_SDA_PIN)) {
    I2cBusRecover (Ctx);
    if (!PinRead (Ctx, GPB0_SDA_PIN)) {
      return FALSE;
    }
  }
  PinDriveLow (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  PinDriveLow (Ctx, GPB0_SCL_PIN);
  I2cDelay ();
  return TRUE;
}

static BOOLEAN
I2cRepeatedStart (PEXYBATT_CONTEXT Ctx)
{
  PinRelease (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  if (!SclReleaseAndWait (Ctx)) {
    return FALSE;
  }
  I2cDelay ();
  if (!PinRead (Ctx, GPB0_SDA_PIN)) {
    return FALSE;
  }
  PinDriveLow (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  PinDriveLow (Ctx, GPB0_SCL_PIN);
  I2cDelay ();
  return TRUE;
}

static VOID
I2cStop (PEXYBATT_CONTEXT Ctx)
{
  PinDriveLow (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  (VOID)SclReleaseAndWait (Ctx);
  I2cDelay ();
  PinRelease (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
}

static BOOLEAN
I2cWriteByte (PEXYBATT_CONTEXT Ctx, UCHAR Byte)
{
  ULONG Bit;
  BOOLEAN Ack;

  for (Bit = 0; Bit < 8u; Bit++) {
    if ((Byte & (0x80u >> Bit)) != 0) {
      PinRelease (Ctx, GPB0_SDA_PIN);
    } else {
      PinDriveLow (Ctx, GPB0_SDA_PIN);
    }
    I2cDelay ();
    if (!SclReleaseAndWait (Ctx)) {
      return FALSE;
    }
    I2cDelay ();
    PinDriveLow (Ctx, GPB0_SCL_PIN);
    I2cDelay ();
  }

  // 9e horloge : ACK de l'esclave (SDA relache, esclave tire bas = 0)
  PinRelease (Ctx, GPB0_SDA_PIN);
  I2cDelay ();
  if (!SclReleaseAndWait (Ctx)) {
    return FALSE;
  }
  I2cDelay ();
  Ack = !PinRead (Ctx, GPB0_SDA_PIN);
  PinDriveLow (Ctx, GPB0_SCL_PIN);
  I2cDelay ();
  return Ack;
}

static BOOLEAN
I2cReadByte (PEXYBATT_CONTEXT Ctx, BOOLEAN SendAck, PUCHAR OutByte)
{
  ULONG Bit;
  UCHAR Val = 0;

  PinRelease (Ctx, GPB0_SDA_PIN);
  for (Bit = 0; Bit < 8u; Bit++) {
    I2cDelay ();
    if (!SclReleaseAndWait (Ctx)) {
      return FALSE;
    }
    Val = (UCHAR)((Val << 1) | (PinRead (Ctx, GPB0_SDA_PIN) ? 1u : 0u));
    I2cDelay ();
    PinDriveLow (Ctx, GPB0_SCL_PIN);
  }

  // 9e horloge : ACK (0) ou NACK (1) du maitre
  if (SendAck) {
    PinDriveLow (Ctx, GPB0_SDA_PIN);
  } else {
    PinRelease (Ctx, GPB0_SDA_PIN);
  }
  I2cDelay ();
  if (!SclReleaseAndWait (Ctx)) {
    PinRelease (Ctx, GPB0_SDA_PIN);
    return FALSE;
  }
  I2cDelay ();
  PinDriveLow (Ctx, GPB0_SCL_PIN);
  PinRelease (Ctx, GPB0_SDA_PIN);
  I2cDelay ();

  *OutByte = Val;
  return TRUE;
}

//
// Unique primitive de transaction sur le bus MAX17050 : lecture mot 16 bits LE.
// Aucun octet de donnee n'est jamais ecrit dans la jauge.
//
static BOOLEAN
Max17050ReadReg16 (PEXYBATT_CONTEXT Ctx, UCHAR Reg, PUSHORT OutVal)
{
  UCHAR Lsb = 0;
  UCHAR Msb = 0;
  BOOLEAN Ok = FALSE;

  WdfWaitLockAcquire (Ctx->I2cLock, NULL);

  if (!I2cStart (Ctx)) {
    goto Out;
  }
  if (!I2cWriteByte (Ctx, (UCHAR)(MAX17050_I2C_ADDR << 1))) {
    goto Out;
  }
  if (!I2cWriteByte (Ctx, Reg)) {
    goto Out;
  }
  if (!I2cRepeatedStart (Ctx)) {
    goto Out;
  }
  if (!I2cWriteByte (Ctx, (UCHAR)((MAX17050_I2C_ADDR << 1) | 1u))) {
    goto Out;
  }
  if (!I2cReadByte (Ctx, TRUE, &Lsb)) {
    goto Out;
  }
  if (!I2cReadByte (Ctx, FALSE, &Msb)) {
    goto Out;
  }
  Ok = TRUE;

Out:
  I2cStop (Ctx);
  WdfWaitLockRelease (Ctx->I2cLock);
  if (Ok) {
    *OutVal = (USHORT)(((USHORT)Msb << 8) | Lsb);
  }
  return Ok;
}

//
// ---------------------------------------------------------------------------
// Acquisition et conversion MAX17050
// ---------------------------------------------------------------------------
//

static ULONG
ConvertVCellMv (USHORT Raw)
{
  // 78,125 uV/LSB == 5/64 mV/LSB exact.
  return ((ULONG)Raw * 5u + 32u) / 64u;
}

static LONG
ConvertCurrentMa (USHORT Raw)
{
  // 1,5625 uV/LSB sur Rsense 10 mOhm == 5/32 mA/LSB exact, signe 16 bits.
  LONG Signed = (LONG)(SHORT)Raw;
  return (Signed * 5) / 32;
}

static ULONG
ConvertSoc001 (USHORT Raw)
{
  // RepSOC = MSB.LSB % (1/256 %/LSB) -> 0..10000 (0,01 %).
  ULONG Val = ((ULONG)Raw * 100u + 128u) / 256u;
  return (Val > EXYBATT_REL_CAP_MAX) ? EXYBATT_REL_CAP_MAX : Val;
}

static LONG
ConvertTemp01C (USHORT Raw)
{
  // 1/256 deg C/LSB signe -> dixiemes de deg C.
  LONG Signed = (LONG)(SHORT)Raw;
  return (Signed * 10) / 256;
}

static NTSTATUS
Max17050PollSample (PEXYBATT_CONTEXT Ctx, PMAX17050_SAMPLE Out, BOOLEAN FirstProbe)
{
  MAX17050_SAMPLE S;

  RtlZeroMemory (&S, sizeof (S));

  if (!Max17050ReadReg16 (Ctx, MAX17050_REG_STATUS, &S.Status) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_FSTAT,  &S.FStat)) {
    return STATUS_IO_DEVICE_ERROR;
  }

  S.Present = ((S.Status & MAX17050_STATUS_BST) == 0);
  S.Por     = ((S.Status & MAX17050_STATUS_POR) != 0);

  if ((S.FStat & MAX17050_FSTAT_DNR) != 0) {
    return STATUS_DEVICE_NOT_READY;
  }

  if (FirstProbe) {
    (VOID)Max17050ReadReg16 (Ctx, MAX17050_REG_VERSION, &S.Version);
  }

  if (!Max17050ReadReg16 (Ctx, MAX17050_REG_REPSOC,     &S.RawRepSoc) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_VCELL,      &S.RawVCell) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_AVGVCELL,   &S.RawAvgVCell) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_CURRENT,    &S.RawCurrent) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_AVGCURRENT, &S.RawAvgCurrent) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_TEMP,       &S.RawTemp) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_FULLCAP,    &S.RawFullCap) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_REPCAP,     &S.RawRepCap) ||
      !Max17050ReadReg16 (Ctx, MAX17050_REG_DESIGNCAP,  &S.RawDesignCap)) {
    return STATUS_IO_DEVICE_ERROR;
  }

  S.Soc001       = ConvertSoc001 (S.RawRepSoc);
  S.VCellMv      = ConvertVCellMv (S.RawVCell);
  S.AvgVCellMv   = ConvertVCellMv (S.RawAvgVCell);
  S.CurrentMa    = ConvertCurrentMa (S.RawCurrent);
  S.AvgCurrentMa = ConvertCurrentMa (S.RawAvgCurrent);
  S.Temp01C      = ConvertTemp01C (S.RawTemp);
  S.FullCapMah   = (ULONG)S.RawFullCap / 2u;
  S.RepCapMah    = (ULONG)S.RawRepCap / 2u;
  S.DesignCapMah = (ULONG)S.RawDesignCap / 2u;

  if (S.Present &&
      ((S.VCellMv < MAX17050_VCELL_MIN_MV) || (S.VCellMv > MAX17050_VCELL_MAX_MV))) {
    return STATUS_DATA_ERROR;
  }

  S.Valid = TRUE;
  *Out = S;
  return STATUS_SUCCESS;
}

static ULONG
ComputePowerState (const MAX17050_SAMPLE *S, ULONG PrevPowerState)
{
  ULONG State = 0;

  if (!S->Present) {
    return BATTERY_POWER_ON_LINE;
  }

  if (S->AvgCurrentMa > MAX17050_CHG_THRESH_MA) {
    State = BATTERY_POWER_ON_LINE | BATTERY_CHARGING;
  } else if (S->AvgCurrentMa < MAX17050_DSG_THRESH_MA) {
    State = BATTERY_DISCHARGING;
  } else if ((S->Soc001 >= 9800u) && (S->VCellMv >= 4200u)) {
    // Fin de charge CV / float : courant quasi nul mais chargeur probablement branche.
    State = BATTERY_POWER_ON_LINE;
  } else if (PrevPowerState != 0) {
    State = PrevPowerState & (BATTERY_POWER_ON_LINE | BATTERY_CHARGING | BATTERY_DISCHARGING);
  } else {
    State = BATTERY_DISCHARGING;
  }

  if ((S->Soc001 <= EXYBATT_CRITICAL_SOC001) && ((State & BATTERY_CHARGING) == 0)) {
    State |= BATTERY_CRITICAL;
  }
  return State;
}

static VOID
LogSample (const MAX17050_SAMPLE *S, ULONG PowerState, BOOLEAN IncludeVersion)
{
  LONG AbsT = (S->Temp01C < 0) ? -S->Temp01C : S->Temp01C;
  const char *SignT = (S->Temp01C < 0) ? "-" : "";

  if (IncludeVersion) {
    OsLog ("exybatt: ver=0x%04x st=0x%04x%s fstat=0x%04x design=%lu mAh full=%lu mAh",
           S->Version, S->Status, S->Por ? " (POR!)" : "", S->FStat,
           S->DesignCapMah, S->FullCapMah);
  }

  OsLog ("exybatt: soc=%lu.%02lu%% vcell=%lu mV (avg=%lu) i=%ld mA (avg=%ld) t=%s%ld.%ld C full=%lu rep=%lu st=0x%04x ps=0x%lx",
         S->Soc001 / 100u, S->Soc001 % 100u,
         S->VCellMv, S->AvgVCellMv,
         S->CurrentMa, S->AvgCurrentMa,
         SignT, AbsT / 10, AbsT % 10,
         S->FullCapMah, S->RepCapMah,
         S->Status, PowerState);
}

static VOID
CommitSample (PEXYBATT_CONTEXT Ctx, const MAX17050_SAMPLE *S, BOOLEAN ForceLog)
{
  BOOLEAN  First;
  BOOLEAN  TagChanged = FALSE;
  BOOLEAN  ShouldNotify = FALSE;
  BOOLEAN  NeedLog = ForceLog;
  ULONG    NewPowerState;
  ULONG    PrevSoc = 0;
  ULONG    PrevPs;
  PVOID    ClassHandle;

  WdfSpinLockAcquire (Ctx->StateLock);
  First         = !Ctx->HaveSample;
  PrevPs        = Ctx->PowerState;
  if (Ctx->HaveSample) {
    PrevSoc = Ctx->Sample.Soc001;
    if (Ctx->Sample.Present != S->Present) {
      TagChanged = TRUE;
    }
  }

  NewPowerState = ComputePowerState (S, PrevPs);
  Ctx->Sample   = *S;
  Ctx->HaveSample = TRUE;
  Ctx->PowerState = NewPowerState;
  Ctx->ConsecutiveErr = 0;

  if (!S->Present) {
    Ctx->BatteryTag = BATTERY_TAG_INVALID;
  } else if (Ctx->BatteryTag == BATTERY_TAG_INVALID) {
    Ctx->BatteryTag = 1u;
    TagChanged = TRUE;
  } else if (TagChanged) {
    Ctx->BatteryTag++;
    if (Ctx->BatteryTag == BATTERY_TAG_INVALID) {
      Ctx->BatteryTag = 1u;
    }
  }

  if (TagChanged || (First)) {
    ShouldNotify = TRUE;
    NeedLog = TRUE;
  } else if (NewPowerState != PrevPs) {
    ShouldNotify = TRUE;
    NeedLog = TRUE;
  } else if ((S->Soc001 / 100u) != (PrevSoc / 100u)) {
    ShouldNotify = TRUE;
  } else if (Ctx->NotifyArmed) {
    if ((NewPowerState != Ctx->NotifyPowerState) ||
        (S->Soc001 <= Ctx->NotifyLowCap) ||
        (S->Soc001 >= Ctx->NotifyHighCap)) {
      ShouldNotify = TRUE;
    }
  }

  if ((Ctx->TickCount % EXYBATT_LOG_EVERY_N_TICKS) == 0) {
    NeedLog = TRUE;
  }
  ClassHandle = Ctx->ClassHandle;
  WdfSpinLockRelease (Ctx->StateLock);

  if (NeedLog) {
    LogSample (S, NewPowerState, First);
  }
  if (ShouldNotify && (ClassHandle != NULL)) {
    (VOID)BatteryClassStatusNotify (ClassHandle);
  }
}

//
// ---------------------------------------------------------------------------
// Callbacks miniclasse battc.sys et WMI
// ---------------------------------------------------------------------------
//

_Use_decl_annotations_
static NTSTATUS
ExyBattQueryTag (PVOID Context, PULONG BatteryTag)
{
  PEXYBATT_CONTEXT Ctx = (PEXYBATT_CONTEXT)Context;
  NTSTATUS Status;

  WdfSpinLockAcquire (Ctx->StateLock);
  if (Ctx->HaveSample && Ctx->Sample.Present && (Ctx->BatteryTag != BATTERY_TAG_INVALID)) {
    *BatteryTag = Ctx->BatteryTag;
    Status = STATUS_SUCCESS;
  } else {
    *BatteryTag = BATTERY_TAG_INVALID;
    Status = STATUS_NO_SUCH_DEVICE;
  }
  WdfSpinLockRelease (Ctx->StateLock);
  return Status;
}

static NTSTATUS
CopyStringResult (PCWSTR Src, PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
  size_t Bytes = (wcslen (Src) + 1u) * sizeof (WCHAR);
  *ReturnedLength = (ULONG)Bytes;
  if (BufferLength < Bytes) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  RtlCopyMemory (Buffer, Src, Bytes);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattQueryInformation (
  PVOID                           Context,
  ULONG                           BatteryTag,
  BATTERY_QUERY_INFORMATION_LEVEL Level,
  LONG                            AtRate,
  PVOID                           Buffer,
  ULONG                           BufferLength,
  PULONG                          ReturnedLength
  )
{
  PEXYBATT_CONTEXT Ctx = (PEXYBATT_CONTEXT)Context;
  MAX17050_SAMPLE S;
  ULONG Tag;
  BATTERY_INFORMATION Info;
  BATTERY_REPORTING_SCALE Scale;
  ULONG TempK01;
  ULONG TimeVal;

  UNREFERENCED_PARAMETER (AtRate);

  WdfSpinLockAcquire (Ctx->StateLock);
  Tag = Ctx->BatteryTag;
  S   = Ctx->Sample;
  WdfSpinLockRelease (Ctx->StateLock);

  if ((Tag == BATTERY_TAG_INVALID) || (BatteryTag != Tag) || !S.Valid || !S.Present) {
    return STATUS_NO_SUCH_DEVICE;
  }

  *ReturnedLength = 0;

  switch (Level) {
    case BatteryInformation:
      RtlZeroMemory (&Info, sizeof (Info));
      Info.Capabilities        = BATTERY_SYSTEM_BATTERY | BATTERY_CAPACITY_RELATIVE;
      Info.Technology          = 1;
      Info.Chemistry[0]        = 'L';
      Info.Chemistry[1]        = 'I';
      Info.Chemistry[2]        = 'O';
      Info.Chemistry[3]        = 'N';
      Info.DesignedCapacity    = EXYBATT_REL_CAP_MAX;
      Info.FullChargedCapacity = EXYBATT_REL_CAP_MAX;
      Info.DefaultAlert1       = EXYBATT_CRITICAL_SOC001;
      Info.DefaultAlert2       = 1000u;
      Info.CriticalBias        = 0;
      Info.CycleCount          = 0;
      *ReturnedLength = sizeof (Info);
      if (BufferLength < sizeof (Info)) {
        return STATUS_BUFFER_TOO_SMALL;
      }
      RtlCopyMemory (Buffer, &Info, sizeof (Info));
      return STATUS_SUCCESS;

    case BatteryGranularityInformation:
      Scale.Granularity = 1u;
      Scale.Capacity    = EXYBATT_REL_CAP_MAX;
      *ReturnedLength   = sizeof (Scale);
      if (BufferLength < sizeof (Scale)) {
        return STATUS_BUFFER_TOO_SMALL;
      }
      RtlCopyMemory (Buffer, &Scale, sizeof (Scale));
      return STATUS_SUCCESS;

    case BatteryTemperature:
      // Unites Windows : dixiemes de Kelvin (0 deg C = 2731,5 -> 2731).
      TempK01 = (S.Temp01C > -2731) ? (ULONG)(2731 + S.Temp01C) : 0u;
      *ReturnedLength = sizeof (ULONG);
      if (BufferLength < sizeof (ULONG)) {
        return STATUS_BUFFER_TOO_SMALL;
      }
      RtlCopyMemory (Buffer, &TempK01, sizeof (ULONG));
      return STATUS_SUCCESS;

    case BatteryEstimatedTime:
      TimeVal = BATTERY_UNKNOWN_TIME;
      *ReturnedLength = sizeof (ULONG);
      if (BufferLength < sizeof (ULONG)) {
        return STATUS_BUFFER_TOO_SMALL;
      }
      RtlCopyMemory (Buffer, &TimeVal, sizeof (ULONG));
      return STATUS_SUCCESS;

    case BatteryDeviceName:
      return CopyStringResult (L"MAX17050", Buffer, BufferLength, ReturnedLength);

    case BatteryManufactureName:
      return CopyStringResult (L"Samsung", Buffer, BufferLength, ReturnedLength);

    case BatteryUniqueID:
      return CopyStringResult (L"SM-T700-MAX17050-0", Buffer, BufferLength, ReturnedLength);

    case BatterySerialNumber:
      return CopyStringResult (L"0001", Buffer, BufferLength, ReturnedLength);

    case BatteryManufactureDate:
    default:
      return STATUS_INVALID_DEVICE_REQUEST;
  }
}

_Use_decl_annotations_
static NTSTATUS
ExyBattSetInformation (
  PVOID                         Context,
  ULONG                         BatteryTag,
  BATTERY_SET_INFORMATION_LEVEL Level,
  PVOID                         Buffer
  )
{
  UNREFERENCED_PARAMETER (Context);
  UNREFERENCED_PARAMETER (BatteryTag);
  UNREFERENCED_PARAMETER (Level);
  UNREFERENCED_PARAMETER (Buffer);
  return STATUS_INVALID_DEVICE_REQUEST;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattQueryStatus (
  PVOID           Context,
  ULONG           BatteryTag,
  PBATTERY_STATUS BatteryStatus
  )
{
  PEXYBATT_CONTEXT Ctx = (PEXYBATT_CONTEXT)Context;
  NTSTATUS Status;

  WdfSpinLockAcquire (Ctx->StateLock);
  if ((Ctx->BatteryTag == BATTERY_TAG_INVALID) || (BatteryTag != Ctx->BatteryTag) ||
      !Ctx->HaveSample || !Ctx->Sample.Valid || !Ctx->Sample.Present) {
    Status = STATUS_NO_SUCH_DEVICE;
  } else {
    BatteryStatus->PowerState = Ctx->PowerState;
    BatteryStatus->Capacity   = Ctx->Sample.Soc001;
    BatteryStatus->Voltage    = Ctx->Sample.VCellMv;
    // Capacite relative : ne jamais melanger mA avec des centiemes de %.
    BatteryStatus->Rate       = (LONG)BATTERY_UNKNOWN_RATE;
    Status = STATUS_SUCCESS;
  }
  WdfSpinLockRelease (Ctx->StateLock);
  return Status;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattSetStatusNotify (
  PVOID           Context,
  ULONG           BatteryTag,
  PBATTERY_NOTIFY BatteryNotify
  )
{
  PEXYBATT_CONTEXT Ctx = (PEXYBATT_CONTEXT)Context;
  NTSTATUS Status;

  WdfSpinLockAcquire (Ctx->StateLock);
  if ((Ctx->BatteryTag == BATTERY_TAG_INVALID) || (BatteryTag != Ctx->BatteryTag)) {
    Status = STATUS_NO_SUCH_DEVICE;
  } else {
    Ctx->NotifyArmed      = TRUE;
    Ctx->NotifyPowerState = BatteryNotify->PowerState;
    Ctx->NotifyLowCap     = BatteryNotify->LowCapacity;
    Ctx->NotifyHighCap    = BatteryNotify->HighCapacity;
    Status = STATUS_SUCCESS;
  }
  WdfSpinLockRelease (Ctx->StateLock);
  return Status;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattDisableStatusNotify (PVOID Context)
{
  PEXYBATT_CONTEXT Ctx = (PEXYBATT_CONTEXT)Context;

  WdfSpinLockAcquire (Ctx->StateLock);
  Ctx->NotifyArmed = FALSE;
  WdfSpinLockRelease (Ctx->StateLock);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattQueryWmiRegInfo (
  PDEVICE_OBJECT   DeviceObject,
  PULONG           RegFlags,
  PUNICODE_STRING  InstanceName,
  PUNICODE_STRING *RegistryPath,
  PUNICODE_STRING  MofResourceName,
  PDEVICE_OBJECT  *Pdo
  )
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (WdfWdmDeviceGetWdfDeviceHandle (DeviceObject));

  UNREFERENCED_PARAMETER (InstanceName);
  UNREFERENCED_PARAMETER (MofResourceName);

  *RegFlags     = WMIREG_FLAG_INSTANCE_PDO;
  *RegistryPath = &gRegistryPath;
  *Pdo          = Ctx->Pdo;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS
ExyBattQueryWmiDataBlock (
  PDEVICE_OBJECT DeviceObject,
  PIRP           Irp,
  ULONG          GuidIndex,
  ULONG          InstanceIndex,
  ULONG          InstanceCount,
  PULONG         InstanceLengthArray,
  ULONG          BufferAvail,
  PUCHAR         Buffer
  )
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (WdfWdmDeviceGetWdfDeviceHandle (DeviceObject));
  NTSTATUS Status;

  UNREFERENCED_PARAMETER (InstanceIndex);
  UNREFERENCED_PARAMETER (InstanceCount);

  if (Ctx->ClassHandle == NULL) {
    Status = STATUS_WMI_GUID_NOT_FOUND;
  } else {
    Status = BatteryClassQueryWmiDataBlock (Ctx->ClassHandle,
                                            DeviceObject,
                                            Irp,
                                            GuidIndex,
                                            InstanceLengthArray,
                                            BufferAvail,
                                            Buffer);
  }
  if (Status == STATUS_WMI_GUID_NOT_FOUND) {
    Status = WmiCompleteRequest (DeviceObject, Irp, Status, 0, IO_NO_INCREMENT);
  }
  return Status;
}

//
// ---------------------------------------------------------------------------
// Pretraitement des IRP WDM (battc.sys exige des IRP WDM bruts)
// ---------------------------------------------------------------------------
//

NTSTATUS
EvtPreprocessDeviceControl (WDFDEVICE Device, PIRP Irp)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);
  NTSTATUS Status;

  if (Ctx->ClassHandle != NULL) {
    Status = BatteryClassIoctl (Ctx->ClassHandle, Irp);
    if (Status != STATUS_NOT_SUPPORTED) {
      return Status;
    }
  }

  IoSkipCurrentIrpStackLocation (Irp);
  return WdfDeviceWdmDispatchPreprocessedIrp (Device, Irp);
}

NTSTATUS
EvtPreprocessSystemControl (WDFDEVICE Device, PIRP Irp)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);
  SYSCTL_IRP_DISPOSITION Disposition = IrpForward;
  NTSTATUS Status;

  if (Ctx->ClassHandle != NULL) {
    Status = BatteryClassSystemControl (Ctx->ClassHandle,
                                        &Ctx->WmiLibContext,
                                        Ctx->Fdo,
                                        Irp,
                                        &Disposition);
    if (Disposition == IrpProcessed) {
      return Status;
    }
    if (Disposition == IrpNotCompleted) {
      Irp->IoStatus.Status = Status;
      IoCompleteRequest (Irp, IO_NO_INCREMENT);
      return Status;
    }
  }

  IoSkipCurrentIrpStackLocation (Irp);
  return WdfDeviceWdmDispatchPreprocessedIrp (Device, Irp);
}

//
// ---------------------------------------------------------------------------
// Sondage periodique (Timer DPC -> WorkItem PASSIVE_LEVEL)
// ---------------------------------------------------------------------------
//

VOID
EvtPollTimer (WDFTIMER Timer)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (WdfTimerGetParentObject (Timer));
  WdfWorkItemEnqueue (Ctx->PollWorkItem);
}

VOID
EvtPollWorkItem (WDFWORKITEM WorkItem)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (WdfWorkItemGetParentObject (WorkItem));
  MAX17050_SAMPLE Sample;
  NTSTATUS Status;
  BOOLEAN FirstSample;

  Ctx->TickCount++;
  WdfSpinLockAcquire (Ctx->StateLock);
  FirstSample = !Ctx->HaveSample;
  WdfSpinLockRelease (Ctx->StateLock);

  Status = Max17050PollSample (Ctx, &Sample, FirstSample);
  if (NT_SUCCESS (Status)) {
    CommitSample (Ctx, &Sample, FALSE);
    return;
  }

  Ctx->ConsecutiveErr++;
  if ((Ctx->ConsecutiveErr == 1u) || ((Ctx->ConsecutiveErr % 6u) == 0)) {
    OsLog ("exybatt: lecture MAX17050 ignoree/erreur st=0x%08lx (n=%lu)", Status, Ctx->ConsecutiveErr);
  }
}

//
// ---------------------------------------------------------------------------
// PnP / Cycle de vie KMDF
// ---------------------------------------------------------------------------
//

NTSTATUS
EvtPrepareHardware (WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);
  ULONG Count = WdfCmResourceListGetCount (Trans);
  PHYSICAL_ADDRESS BasePa = { 0 };
  ULONG MapLen = 0;
  MAX17050_SAMPLE First;
  NTSTATUS Status;

  UNREFERENCED_PARAMETER (Raw);

  for (ULONG i = 0; i < Count; i++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = WdfCmResourceListGetDescriptor (Trans, i);
    if (Desc->Type == CmResourceTypeMemory) {
      BasePa = Desc->u.Memory.Start;
      MapLen = Desc->u.Memory.Length;
      break;
    }
  }

  if (MapLen < GPIO_B_MIN_SIZE) {
    OsLog ("exybatt: ressource GPIO_B absente ou trop petite (%lu)", MapLen);
    return STATUS_RESOURCE_TYPE_NOT_FOUND;
  }

  Ctx->GpioB = (volatile ULONG *)MmMapIoSpace (BasePa, MapLen, MmNonCached);
  if (Ctx->GpioB == NULL) {
    OsLog ("exybatt: MmMapIoSpace(0x%08lx, %lu) echec", BasePa.LowPart, MapLen);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  Ctx->GpioBSize = MapLen;

  OsLog ("exybatt: GPIO_B PA=0x%08lx GPB0 pre CON=0x%08lx DAT=0x%08lx PUD=0x%08lx",
         BasePa.LowPart,
         GpbRd (Ctx, GPB0_CON_OFFSET),
         GpbRd (Ctx, GPB0_DAT_OFFSET),
         GpbRd (Ctx, GPB0_PUD_OFFSET));

  Status = Max17050PollSample (Ctx, &First, TRUE);
  if (NT_SUCCESS (Status)) {
    CommitSample (Ctx, &First, TRUE);
  } else {
    OsLog ("exybatt: sonde initiale MAX17050 differee (st=0x%08lx)", Status);
  }

  return STATUS_SUCCESS;
}

NTSTATUS
EvtReleaseHardware (WDFDEVICE Device, WDFCMRESLIST Trans)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);

  UNREFERENCED_PARAMETER (Trans);

  if (Ctx->GpioB != NULL) {
    MmUnmapIoSpace ((PVOID)Ctx->GpioB, Ctx->GpioBSize);
    Ctx->GpioB = NULL;
    Ctx->GpioBSize = 0;
  }
  return STATUS_SUCCESS;
}

NTSTATUS
EvtSelfManagedIoInit (WDFDEVICE Device)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);
  BATTERY_MINIPORT_INFO_V1_1 Info;
  PVOID ClassHandle = NULL;
  NTSTATUS Status;

  if (Ctx->ClassHandle == NULL) {
    RtlZeroMemory (&Info, sizeof (Info));
    Info.MajorVersion        = BATTERY_CLASS_MAJOR_VERSION;
    Info.MinorVersion        = BATTERY_CLASS_MINOR_VERSION_1;
    Info.Context             = Ctx;
    Info.QueryTag            = ExyBattQueryTag;
    Info.QueryInformation    = ExyBattQueryInformation;
    Info.SetInformation      = ExyBattSetInformation;
    Info.QueryStatus         = ExyBattQueryStatus;
    Info.SetStatusNotify     = ExyBattSetStatusNotify;
    Info.DisableStatusNotify = ExyBattDisableStatusNotify;
    Info.Pdo                 = Ctx->Pdo;
    Info.DeviceName          = NULL;
    Info.Fdo                 = Ctx->Fdo;

    Status = BatteryClassInitializeDevice ((PBATTERY_MINIPORT_INFO)&Info, &ClassHandle);
    if (!NT_SUCCESS (Status)) {
      OsLog ("exybatt: BatteryClassInitializeDevice echec 0x%08lx", Status);
      return Status;
    }

    WdfSpinLockAcquire (Ctx->StateLock);
    Ctx->ClassHandle = ClassHandle;
    WdfSpinLockRelease (Ctx->StateLock);
    OsLog ("exybatt: battc enregistre (handle=%p tag=%lu)", ClassHandle, Ctx->BatteryTag);
  }

  WdfTimerStart (Ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS (EXYBATT_POLL_INTERVAL_MS));
  return STATUS_SUCCESS;
}

VOID
EvtSelfManagedIoCleanup (WDFDEVICE Device)
{
  PEXYBATT_CONTEXT Ctx = GetBattCtx (Device);
  PVOID ClassHandle;

  WdfTimerStop (Ctx->PollTimer, TRUE);
  WdfWorkItemFlush (Ctx->PollWorkItem);

  WdfSpinLockAcquire (Ctx->StateLock);
  ClassHandle = Ctx->ClassHandle;
  Ctx->ClassHandle = NULL;
  WdfSpinLockRelease (Ctx->StateLock);

  if (ClassHandle != NULL) {
    (VOID)BatteryClassUnload (ClassHandle);
  }
}

NTSTATUS
EvtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
  WDF_OBJECT_ATTRIBUTES Attr;
  WDF_TIMER_CONFIG TimerCfg;
  WDF_WORKITEM_CONFIG WorkCfg;
  WDFDEVICE Dev;
  PEXYBATT_CONTEXT Ctx;
  NTSTATUS Status;

  UNREFERENCED_PARAMETER (Driver);

  WdfDeviceInitSetDeviceType (Init, FILE_DEVICE_BATTERY);
  WdfDeviceInitSetIoType (Init, WdfDeviceIoBuffered);

  WdfDeviceInitAssignWdmIrpPreprocessCallback (Init,
                                              EvtPreprocessDeviceControl,
                                              IRP_MJ_DEVICE_CONTROL,
                                              NULL,
                                              0);
  WdfDeviceInitAssignWdmIrpPreprocessCallback (Init,
                                              EvtPreprocessSystemControl,
                                              IRP_MJ_SYSTEM_CONTROL,
                                              NULL,
                                              0);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware      = EvtPrepareHardware;
  Pnp.EvtDeviceReleaseHardware      = EvtReleaseHardware;
  Pnp.EvtDeviceSelfManagedIoInit    = EvtSelfManagedIoInit;
  Pnp.EvtDeviceSelfManagedIoCleanup = EvtSelfManagedIoCleanup;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attr, EXYBATT_CONTEXT);
  Status = WdfDeviceCreate (&Init, &Attr, &Dev);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Ctx = GetBattCtx (Dev);
  RtlZeroMemory (Ctx, sizeof (*Ctx));
  Ctx->Device = Dev;
  Ctx->Pdo    = WdfDeviceWdmGetPhysicalDevice (Dev);
  Ctx->Fdo    = WdfDeviceWdmGetDeviceObject (Dev);

  Ctx->WmiLibContext.GuidCount         = 0;
  Ctx->WmiLibContext.GuidList          = NULL;
  Ctx->WmiLibContext.QueryWmiRegInfo   = ExyBattQueryWmiRegInfo;
  Ctx->WmiLibContext.QueryWmiDataBlock = ExyBattQueryWmiDataBlock;

  WDF_OBJECT_ATTRIBUTES_INIT (&Attr);
  Attr.ParentObject = Dev;
  Status = WdfWaitLockCreate (&Attr, &Ctx->I2cLock);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_OBJECT_ATTRIBUTES_INIT (&Attr);
  Attr.ParentObject = Dev;
  Status = WdfSpinLockCreate (&Attr, &Ctx->StateLock);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_WORKITEM_CONFIG_INIT (&WorkCfg, EvtPollWorkItem);
  WorkCfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT (&Attr);
  Attr.ParentObject = Dev;
  Status = WdfWorkItemCreate (&WorkCfg, &Attr, &Ctx->PollWorkItem);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_TIMER_CONFIG_INIT_PERIODIC (&TimerCfg, EvtPollTimer, EXYBATT_POLL_INTERVAL_MS);
  TimerCfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT (&Attr);
  Attr.ParentObject = Dev;
  Status = WdfTimerCreate (&TimerCfg, &Attr, &Ctx->PollTimer);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  return STATUS_SUCCESS;
}

VOID
EvtDriverUnload (WDFDRIVER Driver)
{
  UNREFERENCED_PARAMETER (Driver);
  if (gRegistryPath.Buffer != NULL) {
    ExFreePoolWithTag (gRegistryPath.Buffer, EXYBATT_POOL_TAG);
    RtlZeroMemory (&gRegistryPath, sizeof (gRegistryPath));
  }
}

NTSTATUS
DriverEntry (PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
  WDF_DRIVER_CONFIG Cfg;

  OsLogInit ();
  OsLog ("exybatt: DriverEntry");

  if ((RegistryPath != NULL) && (RegistryPath->Length > 0)) {
    USHORT Bytes = RegistryPath->Length;
    gRegistryPath.Buffer = (PWCHAR)ExAllocatePoolWithTag (NonPagedPoolNx, Bytes + sizeof (WCHAR), EXYBATT_POOL_TAG);
    if (gRegistryPath.Buffer != NULL) {
      RtlCopyMemory (gRegistryPath.Buffer, RegistryPath->Buffer, Bytes);
      gRegistryPath.Buffer[Bytes / sizeof (WCHAR)] = L'\0';
      gRegistryPath.Length        = Bytes;
      gRegistryPath.MaximumLength = Bytes + sizeof (WCHAR);
    }
  }

  WDF_DRIVER_CONFIG_INIT (&Cfg, EvtDeviceAdd);
  Cfg.EvtDriverUnload = EvtDriverUnload;
  return WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
}
