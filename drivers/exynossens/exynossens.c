/** @file
  exynossens : pilote capteur HID (accéléromètre 3 axes Bosch BMI055 / BMA255)
  pour la rotation automatique native sous Windows RT 8.1 (SM-T700 klimtwifi).

  - Pile : mshidkmdf.sys (fonction HID) + exynossens.sys (filtre inférieur KMDF 1.13),
    sur ACPI\EXYN5021 (ou ROOT\EXYN5021 pour essai sans flash DSDT).
  - Matériel réel SM-T700 (third_party/kernel-klimt, pas de hub SSP STM32) :
      Bus S3C I2C3 (0x12C90000), horloge CLK_GATE_IP_PERIC bit 9, broches
      GPA1(2)=SDA / GPA1(3)=SCL (SFN 3 + pull-up, masquage strict bits [15:8]).
      Esclaves I2C3 sondés en lecture seule au démarrage :
        - 0x18 : Bosch BMI055 Accel (BMA255, CHIP_ID 0x00 = 0xFA, ±2g -> 1024 LSB/g)
        - 0x68 : Bosch BMI055 Gyro  (BMG160, CHIP_ID 0x00 = 0x0F)
        - 0x0C : AKM AK09911C Mag   (WIA1=0x48, WIA2=0x05)
        - 0x10 : Capella CM3323 RGB/Light
  - Rapports HID Sensor HUTRR39b (Usage Page 0x20, Sensor Collection 0x01,
    Accelerometer 3D 0x73, Report ID 1) consommés directement par SensorsHid.dll :
      - Aucune écriture PMIC / régulateur / tension, aucun flash MCU.
      - Axe configurable via HKLM\...\Services\exynossens\Parameters\AxisMode (DWORD, 0=défaut).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>
#include "oslog.h"

//
// Adresses matérielles Exynos 5420 (SM-T700 S3C I2C3)
//
#define I2C3_PA               0x12C90000u
#define CMU_PERIC_PA          0x10020000u
#define GPIO_B_PA             0x14010000u

#define CLK_GATE_IP_PERIC     0x0950u
#define I2C3_GATE_BIT         (1u << 9)

#define GPA1_CON              0x0020u
#define GPA1_PUD              0x0028u
#define GPA1_I2C3_CON_MASK    0x0000FF00u   // GPA1(2)=[11:8], GPA1(3)=[15:12]
#define GPA1_I2C3_CON_SFN3    0x00003300u
#define GPA1_I2C3_PUD_MASK    0x000000F0u   // GPA1(2)=[5:4], GPA1(3)=[7:6]
#define GPA1_I2C3_PUD_UP      0x000000F0u

//
// Contrôleur S3C I2C (drivers/exynosi2c/exynosi2c.c)
//
#define IICCON                0x00u
#define IICSTAT               0x04u
#define IICADD                0x08u
#define IICDS                 0x0Cu

#define IICCON_ACKEN          (1u << 7)
#define IICCON_TXDIV          (1u << 6)
#define IICCON_IRQEN          (1u << 5)
#define IICCON_IRQPEND        (1u << 4)
#define IICCON_SCALE          0x0Fu

#define IICSTAT_MODE_RX       (2u << 6)
#define IICSTAT_MODE_TX       (3u << 6)
#define IICSTAT_START         (1u << 5)
#define IICSTAT_TXRXEN        (1u << 4)
#define IICSTAT_NACK          (1u << 0)

#define I2C_INPUT_CLOCK_HZ    66000000u
#define I2C3_BUS_HZ           100000u
#define I2C_BYTE_TIMEOUT_US   10000u

//
// Adresses I2C 7 bits des capteurs SM-T700 (board-universal5420-sensor.c)
//
#define BMA255_ADDR           0x18u
#define BMG160_ADDR           0x68u
#define AK09911C_ADDR         0x0Cu
#define CM3323_ADDR           0x10u

//
// Registres Bosch BMI055 Accéléromètre (bma255_reg.h)
//
#define BMA255_REG_CHIP_ID    0x00u
#define BMA255_REG_X_LSB      0x02u
#define BMA255_REG_RANGE_SEL  0x0Fu
#define BMA255_REG_BW_SEL     0x10u
#define BMA255_REG_MODE_CTRL  0x11u
#define BMA255_REG_LOW_NOISE  0x12u

#define BMA255_CHIP_ID_VAL    0xFAu
#define BMA255_RANGE_2G       0x03u         // ±2g : 1024 LSB/g
#define BMA255_BW_31_25HZ     0x0Au
#define BMA255_MODE_NORMAL    0x00u
#define BMA255_MODE_SUSPEND   0x80u

//
// Constantes HID Sensor (HUTRR39b — valeurs 1-based pour Named Array HID)
//
#define SENSOR_REPORT_ID                  1u
#define DEFAULT_REPORT_INTERVAL_MS        100u
#define MIN_REPORT_INTERVAL_MS            50u
#define MAX_REPORT_INTERVAL_MS            2000u
#define DEFAULT_SENSITIVITY_MG            25u
#define RANGE_MAX_MG                      2000
#define RANGE_MIN_MG                      (-2000)

// ConnectionType (0x0309) : 1=Integrated, 2=Attached, 3=External
#define CONN_TYPE_INTEGRATED              1u
// ReportingState (0x0316) : 1=NoEvents, 2=AllEvents, 3=Threshold
#define REP_STATE_NO_EVENTS               1u
#define REP_STATE_ALL_EVENTS              2u
#define REP_STATE_THRESHOLD               3u
// PowerState (0x0319) : 1=Undefined, 2=D0Full, 3=D1Low, 4=D2Standby, 5=D3Sleep, 6=D4Off
#define PWR_STATE_D0_FULL                 2u
// SensorState (0x0201) : 1=Unknown, 2=Ready, 3=NotAvailable, 4=NoData, 5=Init, 6=Denied, 7=Error
#define SENS_STATE_UNKNOWN                1u
#define SENS_STATE_READY                  2u
#define SENS_STATE_ERROR                  7u
// SensorEvent (0x0202) : 1=Unknown, 2=StateChanged, 3=PropChanged, 4=DataUpdated, 5=PollResponse
#define SENS_EVENT_DATA_UPDATED           4u
#define SENS_EVENT_POLL_RESPONSE          5u

#define SENS_VID                          0x04E8u
#define SENS_PID                          0x7055u
#define SENS_VER                          0x0100u

//
// Descripteur HID Sensor HUTRR39b (Usage Page 0x20 : Sensor Collection -> Accelerometer 3D)
//
static const UCHAR mReportDescriptor[] = {
  0x05, 0x20,             // Usage Page (Sensor)
  0x09, 0x01,             // Usage (Sensor Collection) -> HID_DEVICE_UP:0020_U:0001
  0xA1, 0x01,             // Collection (Application)
    0x85, SENSOR_REPORT_ID, // Report ID (1)
    0x09, 0x73,           //   Usage (Motion: Accelerometer 3D)
    0xA1, 0x00,           //   Collection (Physical)

      // --- Feature Report (15 octets hors ReportId) ---
      // Connection Type (1 octet)
      0x0A, 0x09, 0x03,   //     Usage (Property: Sensor Connection Type)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x03,         //     Logical Maximum (3)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x30, 0x08, //       Usage (PC Integrated) -> 1
        0x0A, 0x31, 0x08, //       Usage (PC Attached)   -> 2
        0x0A, 0x32, 0x08, //       Usage (PC External)   -> 3
        0xB1, 0x00,       //       Feature (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Reporting State (1 octet)
      0x0A, 0x16, 0x03,   //     Usage (Property: Reporting State)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x06,         //     Logical Maximum (6)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x40, 0x08, //       Usage (No Events)             -> 1
        0x0A, 0x41, 0x08, //       Usage (All Events)            -> 2
        0x0A, 0x42, 0x08, //       Usage (Threshold Events)      -> 3
        0x0A, 0x43, 0x08, //       Usage (No Events Wake)        -> 4
        0x0A, 0x44, 0x08, //       Usage (All Events Wake)       -> 5
        0x0A, 0x45, 0x08, //       Usage (Threshold Events Wake) -> 6
        0xB1, 0x00,       //       Feature (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Power State (1 octet)
      0x0A, 0x19, 0x03,   //     Usage (Property: Power State)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x06,         //     Logical Maximum (6)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x50, 0x08, //       Usage (Undefined)     -> 1
        0x0A, 0x51, 0x08, //       Usage (D0 Full Power) -> 2
        0x0A, 0x52, 0x08, //       Usage (D1 Low Power)  -> 3
        0x0A, 0x53, 0x08, //       Usage (D2 Standby)    -> 4
        0x0A, 0x54, 0x08, //       Usage (D3 Sleep)      -> 5
        0x0A, 0x55, 0x08, //       Usage (D4 Power Off)  -> 6
        0xB1, 0x00,       //       Feature (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Sensor State in Feature (1 octet)
      0x0A, 0x01, 0x02,   //     Usage (Event: Sensor State)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x07,         //     Logical Maximum (7)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x00, 0x08, //       Usage (Unknown)       -> 1
        0x0A, 0x01, 0x08, //       Usage (Ready)         -> 2
        0x0A, 0x02, 0x08, //       Usage (Not Available) -> 3
        0x0A, 0x03, 0x08, //       Usage (No Data)       -> 4
        0x0A, 0x04, 0x08, //       Usage (Initializing)  -> 5
        0x0A, 0x05, 0x08, //       Usage (Access Denied) -> 6
        0x0A, 0x06, 0x08, //       Usage (Error)         -> 7
        0xB1, 0x00,       //       Feature (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Report Interval (4 octets, ms)
      0x0A, 0x0E, 0x03,   //     Usage (Property: Report Interval)
      0x15, 0x00,         //     Logical Minimum (0)
      0x27, 0xFF, 0xFF, 0xFF, 0x7F, // Logical Maximum (0x7FFFFFFF)
      0x75, 0x20,         //     Report Size (32)
      0x95, 0x01,         //     Report Count (1)
      0x55, 0x00,         //     Unit Exponent (0)
      0xB1, 0x02,         //     Feature (Data, Var, Abs)

      // Change Sensitivity Abs (2 octets, mG : Unit Exponent -3)
      0x0A, 0x52, 0x14,   //     Usage (Mod Change Sensitivity Abs | Data Acceleration Axis)
      0x15, 0x00,         //     Logical Minimum (0)
      0x26, 0xFF, 0x7F,   //     Logical Maximum (32767)
      0x75, 0x10,         //     Report Size (16)
      0x95, 0x01,         //     Report Count (1)
      0x65, 0x00,         //     Unit (None -> défaut G)
      0x55, 0x0D,         //     Unit Exponent (-3 = milli-G)
      0xB1, 0x02,         //     Feature (Data, Var, Abs)

      // Range Max (2 octets, +2000 mG)
      0x0A, 0x52, 0x24,   //     Usage (Mod Max | Data Acceleration Axis)
      0x16, 0x01, 0x80,   //     Logical Minimum (-32767)
      0x26, 0xFF, 0x7F,   //     Logical Maximum (+32767)
      0x75, 0x10,         //     Report Size (16)
      0x95, 0x01,         //     Report Count (1)
      0x55, 0x0D,         //     Unit Exponent (-3)
      0xB1, 0x02,         //     Feature (Data, Var, Abs)

      // Range Min (2 octets, -2000 mG)
      0x0A, 0x52, 0x34,   //     Usage (Mod Min | Data Acceleration Axis)
      0x16, 0x01, 0x80,   //     Logical Minimum (-32767)
      0x26, 0xFF, 0x7F,   //     Logical Maximum (+32767)
      0x75, 0x10,         //     Report Size (16)
      0x95, 0x01,         //     Report Count (1)
      0x55, 0x0D,         //     Unit Exponent (-3)
      0xB1, 0x02,         //     Feature (Data, Var, Abs)

      // --- Input Report (8 octets hors ReportId) ---
      // Sensor State (1 octet)
      0x55, 0x00,         //     Unit Exponent (0)
      0x0A, 0x01, 0x02,   //     Usage (Event: Sensor State)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x07,         //     Logical Maximum (7)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x00, 0x08, //       Usage (Unknown)       -> 1
        0x0A, 0x01, 0x08, //       Usage (Ready)         -> 2
        0x0A, 0x02, 0x08, //       Usage (Not Available) -> 3
        0x0A, 0x03, 0x08, //       Usage (No Data)       -> 4
        0x0A, 0x04, 0x08, //       Usage (Initializing)  -> 5
        0x0A, 0x05, 0x08, //       Usage (Access Denied) -> 6
        0x0A, 0x06, 0x08, //       Usage (Error)         -> 7
        0x81, 0x00,       //       Input (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Sensor Event (1 octet)
      0x0A, 0x02, 0x02,   //     Usage (Event: Sensor Event)
      0x15, 0x01,         //     Logical Minimum (1)
      0x25, 0x05,         //     Logical Maximum (5)
      0x75, 0x08,         //     Report Size (8)
      0x95, 0x01,         //     Report Count (1)
      0xA1, 0x02,         //     Collection (Logical)
        0x0A, 0x10, 0x08, //       Usage (Unknown)          -> 1
        0x0A, 0x11, 0x08, //       Usage (State Changed)    -> 2
        0x0A, 0x12, 0x08, //       Usage (Property Changed) -> 3
        0x0A, 0x13, 0x08, //       Usage (Data Updated)     -> 4
        0x0A, 0x14, 0x08, //       Usage (Poll Response)    -> 5
        0x81, 0x00,       //       Input (Data, Ary, Abs)
      0xC0,               //     End Collection

      // Acceleration X, Y, Z (3 x INT16 en milli-G)
      0x0A, 0x53, 0x04,   //     Usage (Data: Acceleration X Axis)
      0x0A, 0x54, 0x04,   //     Usage (Data: Acceleration Y Axis)
      0x0A, 0x55, 0x04,   //     Usage (Data: Acceleration Z Axis)
      0x16, 0x01, 0x80,   //     Logical Minimum (-32767)
      0x26, 0xFF, 0x7F,   //     Logical Maximum (+32767)
      0x75, 0x10,         //     Report Size (16)
      0x95, 0x03,         //     Report Count (3)
      0x65, 0x00,         //     Unit (None -> défaut G)
      0x55, 0x0D,         //     Unit Exponent (-3 = 10^-3 G)
      0x81, 0x02,         //     Input (Data, Var, Abs)

    0xC0,                 //   End Collection (Physical)
  0xC0                    // End Collection (Application)
};

static const HID_DESCRIPTOR mHidDescriptor = {
  sizeof (HID_DESCRIPTOR),
  HID_HID_DESCRIPTOR_TYPE,
  0x0100,
  0x00,
  1,
  { { HID_REPORT_DESCRIPTOR_TYPE, sizeof (mReportDescriptor) } }
};

#include <pshpack1.h>
typedef struct _ACCEL_FEATURE_REPORT {
  UCHAR   ReportId;
  UCHAR   ConnectionType;
  UCHAR   ReportingState;
  UCHAR   PowerState;
  UCHAR   SensorState;
  ULONG   ReportInterval;
  USHORT  ChangeSensitivityAbs;
  SHORT   RangeMax;
  SHORT   RangeMin;
} ACCEL_FEATURE_REPORT, *PACCEL_FEATURE_REPORT;

typedef struct _ACCEL_INPUT_REPORT {
  UCHAR   ReportId;
  UCHAR   SensorState;
  UCHAR   SensorEvent;
  SHORT   AccelX;
  SHORT   AccelY;
  SHORT   AccelZ;
} ACCEL_INPUT_REPORT, *PACCEL_INPUT_REPORT;
#include <poppack.h>

C_ASSERT (sizeof (ACCEL_FEATURE_REPORT) == 15);
C_ASSERT (sizeof (ACCEL_INPUT_REPORT) == 9);

typedef struct _DEVICE_CONTEXT {
  WDFDEVICE              Device;
  WDFQUEUE               ReportQueue;
  WDFWAITLOCK            I2cLock;
  WDFSPINLOCK            StateLock;
  WDFTIMER               PollTimer;
  WDFWORKITEM            PollWorkItem;

  PUCHAR                 I2cBase;
  SIZE_T                 I2cSize;
  PUCHAR                 CmuBase;
  PUCHAR                 GpioBBase;

  BOOLEAN                HardwareReady;
  BOOLEAN                AccelReady;
  ULONG                  AxisMode;
  ULONG                  CurrentIntervalMs;
  ACCEL_FEATURE_REPORT   Feature;
  ACCEL_INPUT_REPORT     LastReport;
  SHORT                  LastLogX, LastLogY, LastLogZ;
  BOOLEAN                HaveLastSample;
  ULONG                  PollCount;
  ULONG                  IoctlTraceCount;
  ULONG                  ReportSentCount;
  ULONGLONG              LastPeriodicLogMs;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (DEVICE_CONTEXT, GetCtx)

DRIVER_INITIALIZE                            DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD                    EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE              EvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE              EvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY                      EvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT                       EvtD0Exit;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL  EvtInternalDeviceControl;
EVT_WDF_TIMER                                EvtPollTimer;
EVT_WDF_WORKITEM                             EvtPollWorkItem;

//
// Helpers MMIO / délai / registre
//
static __inline ULONG
RegRd (PUCHAR Base, ULONG Offset)
{
  return READ_REGISTER_ULONG ((PULONG)(Base + Offset));
}

static __inline VOID
RegWr (PUCHAR Base, ULONG Offset, ULONG Val)
{
  WRITE_REGISTER_ULONG ((PULONG)(Base + Offset), Val);
}

static VOID
SleepMs (ULONG Ms)
{
  LARGE_INTEGER Interval;
  Interval.QuadPart = -(LONGLONG)Ms * 10000LL;
  (void)KeDelayExecutionThread (KernelMode, FALSE, &Interval);
}

static ULONGLONG
NowMs (VOID)
{
  return KeQueryInterruptTime () / 10000ULL;
}

static ULONG
ReadAxisModeParam (VOID)
{
  UNICODE_STRING ValName;
  WDFKEY Key = NULL;
  ULONG Val = 0;

  if (NT_SUCCESS (WdfDriverOpenParametersRegistryKey (WdfGetDriver (), KEY_READ,
                                                     WDF_NO_OBJECT_ATTRIBUTES, &Key)) &&
      (Key != NULL)) {
    RtlInitUnicodeString (&ValName, L"AxisMode");
    if (!NT_SUCCESS (WdfRegistryQueryULong (Key, &ValName, &Val))) {
      Val = 0;
    }
    WdfObjectDelete (Key);
  }
  return Val;
}

//
// Contrôleur S3C I2C3 (0x12C90000, polling passif borné — basé sur drivers/exynosi2c)
//
static VOID
I2c3HwInit (PDEVICE_CONTEXT C)
{
  ULONG Pres = 16u, Div, Con, Val;

  // 1. Horloge PERIC bit 9 (s3c2440-i2c.3)
  Val = RegRd (C->CmuBase, CLK_GATE_IP_PERIC);
  if ((Val & I2C3_GATE_BIT) == 0u) {
    RegWr (C->CmuBase, CLK_GATE_IP_PERIC, Val | I2C3_GATE_BIT);
  }

  // 2. Broches GPA1(2)=SDA, GPA1(3)=SCL en SFN(3) + pull-up, masquage strict sur GPA1(2..3)
  Val = RegRd (C->GpioBBase, GPA1_CON);
  Val = (Val & ~GPA1_I2C3_CON_MASK) | GPA1_I2C3_CON_SFN3;
  RegWr (C->GpioBBase, GPA1_CON, Val);

  Val = RegRd (C->GpioBBase, GPA1_PUD);
  Val = (Val & ~GPA1_I2C3_PUD_MASK) | GPA1_I2C3_PUD_UP;
  RegWr (C->GpioBBase, GPA1_PUD, Val);

  // 3. Prescaler / diviseur 100 kHz
  if ((I2C_INPUT_CLOCK_HZ / Pres / (IICCON_SCALE + 1u)) > I2C3_BUS_HZ) {
    Pres = 512u;
  }
  for (Div = 0u; (Div < IICCON_SCALE) && ((I2C_INPUT_CLOCK_HZ / Pres / (Div + 1u)) > I2C3_BUS_HZ); Div++) {
  }
  Con = Div | IICCON_ACKEN | IICCON_IRQEN | ((Pres == 512u) ? IICCON_TXDIV : 0u);
  RegWr (C->I2cBase, IICCON, Con);
  RegWr (C->I2cBase, IICSTAT, 0u);
  RegWr (C->I2cBase, IICADD, 0u);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_MODE_TX | IICSTAT_TXRXEN);
}

static BOOLEAN
I2c3WaitByte (PDEVICE_CONTEXT C, BOOLEAN *OutNack)
{
  ULONG Us;

  if (OutNack != NULL) {
    *OutNack = FALSE;
  }
  for (Us = 0u; Us < I2C_BYTE_TIMEOUT_US; Us++) {
    if ((RegRd (C->I2cBase, IICCON) & IICCON_IRQPEND) != 0u) {
      BOOLEAN Nack = (RegRd (C->I2cBase, IICSTAT) & IICSTAT_NACK) != 0u;
      if (OutNack != NULL) {
        *OutNack = Nack;
      }
      return TRUE;
    }
    KeStallExecutionProcessor (1);
  }
  return FALSE;
}

static __inline VOID
I2c3NextByte (PDEVICE_CONTEXT C)
{
  RegWr (C->I2cBase, IICCON, RegRd (C->I2cBase, IICCON) & ~IICCON_IRQPEND);
}

static VOID
I2c3Stop (PDEVICE_CONTEXT C, BOOLEAN LastWasRead)
{
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | (LastWasRead ? IICSTAT_MODE_RX : IICSTAT_MODE_TX));
  I2c3NextByte (C);
  KeStallExecutionProcessor (20);
}

static BOOLEAN
I2c3WaitIdle (PDEVICE_CONTEXT C)
{
  ULONG Us;
  for (Us = 0u; Us < 5000u; Us++) {
    if ((RegRd (C->I2cBase, IICSTAT) & IICSTAT_START) == 0u) {
      return TRUE;
    }
    KeStallExecutionProcessor (1);
  }
  I2c3HwInit (C);
  return FALSE;
}

static BOOLEAN
I2c3ReadBytes (PDEVICE_CONTEXT C, UCHAR Addr7, UCHAR Reg, PUCHAR Out, ULONG Len)
{
  BOOLEAN Nack = FALSE;
  ULONG i;

  if ((Len == 0u) || (Out == NULL)) {
    return FALSE;
  }

  (void)I2c3WaitIdle (C);

  // Phase 1 : écriture de l'index registre
  RegWr (C->I2cBase, IICCON, RegRd (C->I2cBase, IICCON) | IICCON_ACKEN);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_MODE_TX);
  RegWr (C->I2cBase, IICDS, (ULONG)(Addr7 << 1));
  KeStallExecutionProcessor (1);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_TX);

  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, FALSE);
    return FALSE;
  }

  RegWr (C->I2cBase, IICDS, (ULONG)Reg);
  I2c3NextByte (C);
  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, FALSE);
    return FALSE;
  }

  // Phase 2 : Repeated START + lecture de Len octets
  RegWr (C->I2cBase, IICCON, RegRd (C->I2cBase, IICCON) | IICCON_ACKEN);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_MODE_RX);
  RegWr (C->I2cBase, IICDS, (ULONG)(Addr7 << 1) | 1u);
  KeStallExecutionProcessor (1);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_RX);
  I2c3NextByte (C);

  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, TRUE);
    return FALSE;
  }

  for (i = 0u; i < Len; i++) {
    if (i == (Len - 1u)) {
      RegWr (C->I2cBase, IICCON, RegRd (C->I2cBase, IICCON) & ~IICCON_ACKEN);
    }
    I2c3NextByte (C);
    if (!I2c3WaitByte (C, &Nack)) {
      I2c3Stop (C, TRUE);
      return FALSE;
    }
    Out[i] = (UCHAR)RegRd (C->I2cBase, IICDS);
    if (Nack && (i < (Len - 1u))) {
      I2c3Stop (C, TRUE);
      return FALSE;
    }
  }

  I2c3Stop (C, TRUE);
  return TRUE;
}

static BOOLEAN
I2c3WriteReg (PDEVICE_CONTEXT C, UCHAR Addr7, UCHAR Reg, UCHAR Val)
{
  BOOLEAN Nack = FALSE;

  (void)I2c3WaitIdle (C);

  RegWr (C->I2cBase, IICCON, RegRd (C->I2cBase, IICCON) | IICCON_ACKEN);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_MODE_TX);
  RegWr (C->I2cBase, IICDS, (ULONG)(Addr7 << 1));
  KeStallExecutionProcessor (1);
  RegWr (C->I2cBase, IICSTAT, IICSTAT_TXRXEN | IICSTAT_START | IICSTAT_MODE_TX);

  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, FALSE);
    return FALSE;
  }

  RegWr (C->I2cBase, IICDS, (ULONG)Reg);
  I2c3NextByte (C);
  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, FALSE);
    return FALSE;
  }

  RegWr (C->I2cBase, IICDS, (ULONG)Val);
  I2c3NextByte (C);
  if (!I2c3WaitByte (C, &Nack) || Nack) {
    I2c3Stop (C, FALSE);
    return FALSE;
  }

  I2c3Stop (C, FALSE);
  return TRUE;
}

//
// Sonde capteurs & lecture BMA255
//
static BOOLEAN
ProbeAndInitSensors (PDEVICE_CONTEXT C)
{
  UCHAR BmaId = 0, BmgId = 0, Wia[2] = { 0 }, CmByte = 0;
  BOOLEAN HasBma, HasBmg, HasAkm, HasCm;

  HasBma = I2c3ReadBytes (C, BMA255_ADDR, BMA255_REG_CHIP_ID, &BmaId, 1u);
  HasBmg = I2c3ReadBytes (C, BMG160_ADDR, 0x00u, &BmgId, 1u);
  HasAkm = I2c3ReadBytes (C, AK09911C_ADDR, 0x00u, Wia, 2u);
  HasCm  = I2c3ReadBytes (C, CM3323_ADDR, 0x00u, &CmByte, 1u);

  OsLog ("exynossens: probe I2C3 bma255(0x18)=%u:0x%02x bmg160(0x68)=%u:0x%02x ak09911(0x0c)=%u:%02x%02x cm3323(0x10)=%u:0x%02x",
         HasBma ? 1u : 0u, BmaId,
         HasBmg ? 1u : 0u, BmgId,
         HasAkm ? 1u : 0u, Wia[0], Wia[1],
         HasCm  ? 1u : 0u, CmByte);

  if (!HasBma || (BmaId != BMA255_CHIP_ID_VAL)) {
    OsLog ("exynossens: BMA255 absent ou ID invalide (0x%02x)", BmaId);
    return FALSE;
  }

  // Sortir de suspend -> mode normal, ±2g (1024 LSB/g), bande passante 31,25 Hz
  if (!I2c3WriteReg (C, BMA255_ADDR, BMA255_REG_MODE_CTRL, BMA255_MODE_NORMAL)) {
    return FALSE;
  }
  SleepMs (2);
  (void)I2c3WriteReg (C, BMA255_ADDR, BMA255_REG_LOW_NOISE, 0x00u);
  SleepMs (1);
  if (!I2c3WriteReg (C, BMA255_ADDR, BMA255_REG_RANGE_SEL, BMA255_RANGE_2G) ||
      !I2c3WriteReg (C, BMA255_ADDR, BMA255_REG_BW_SEL, BMA255_BW_31_25HZ)) {
    return FALSE;
  }
  SleepMs (20); // premier échantillon disponible à 31,25 Hz (~16 ms)
  return TRUE;
}

static __inline SHORT
DecodeBma12 (UCHAR Lsb, UCHAR Msb)
{
  SHORT Raw = (SHORT)(((USHORT)Msb << 4) | ((USHORT)(Lsb >> 4) & 0x0Fu));
  if ((Raw & 0x0800) != 0) {
    Raw |= (SHORT)0xF000;
  }
  return Raw;
}

static VOID
MapBmaToWindowsMg (SHORT RawX, SHORT RawY, SHORT RawZ, ULONG AxisMode, PSHORT WinX, PSHORT WinY, PSHORT WinZ)
{
  // Android Klimt (board-universal5420-sensor.c:46, P4):
  //   android = (-RawX, +RawY, -RawZ)
  // Convention Windows Sensor Platform (FaceUp Z = -1G, Portrait droit Y = -1G) = oppose Android :
  //   win = (+RawX, -RawY, +RawZ)
  static const struct { CHAR SrcX, SrcY, SrcZ, SgnX, SgnY, SgnZ; } MapTable[] = {
    { 0, 1, 2,  1, -1,  1 }, // 0 : défaut SM-T700 (Win = -P4)
    { 0, 1, 2, -1,  1, -1 }, // 1 : P4 Android brut (-RawX, +RawY, -RawZ)
    { 1, 0, 2,  1,  1,  1 }, // 2 : XY permutés ++
    { 1, 0, 2, -1, -1,  1 }, // 3 : XY permutés --
    { 1, 0, 2,  1, -1,  1 }, // 4 : XY permutés +-
    { 1, 0, 2, -1,  1,  1 }, // 5 : XY permutés -+
    { 0, 1, 2, -1, -1,  1 }, // 6 : P2 (--+)
    { 0, 1, 2,  1,  1,  1 }, // 7 : brut direct (+++)
    { 0, 1, 2, -1,  1,  1 }, // 8 : (-++)
    { 0, 1, 2,  1, -1, -1 }, // 9 : (+--)
  };
  SHORT R[3];
  ULONG Idx = (AxisMode < RTL_NUMBER_OF (MapTable)) ? AxisMode : 0u;

  R[0] = RawX;
  R[1] = RawY;
  R[2] = RawZ;

  *WinX = (SHORT)((((LONG)R[(ULONG)MapTable[Idx].SrcX] * (LONG)MapTable[Idx].SgnX) * 1000L) / 1024L);
  *WinY = (SHORT)((((LONG)R[(ULONG)MapTable[Idx].SrcY] * (LONG)MapTable[Idx].SgnY) * 1000L) / 1024L);
  *WinZ = (SHORT)((((LONG)R[(ULONG)MapTable[Idx].SrcZ] * (LONG)MapTable[Idx].SgnZ) * 1000L) / 1024L);
}

static BOOLEAN
ReadBmaSample (PDEVICE_CONTEXT C, PSHORT OutX, PSHORT OutY, PSHORT OutZ, PSHORT OutRawX, PSHORT OutRawY, PSHORT OutRawZ)
{
  UCHAR Buf[6];
  SHORT Rx, Ry, Rz;

  if (!I2c3ReadBytes (C, BMA255_ADDR, BMA255_REG_X_LSB, Buf, sizeof (Buf))) {
    return FALSE;
  }

  Rx = DecodeBma12 (Buf[0], Buf[1]);
  Ry = DecodeBma12 (Buf[2], Buf[3]);
  Rz = DecodeBma12 (Buf[4], Buf[5]);
  if (OutRawX) { *OutRawX = Rx; }
  if (OutRawY) { *OutRawY = Ry; }
  if (OutRawZ) { *OutRawZ = Rz; }
  MapBmaToWindowsMg (Rx, Ry, Rz, C->AxisMode, OutX, OutY, OutZ);
  return TRUE;
}

static __inline LONG
AbsDiff16 (SHORT A, SHORT B)
{
  LONG D = (LONG)A - (LONG)B;
  return (D < 0) ? -D : D;
}

//
// Livraison des rapports HID (IOCTL_HID_READ_REPORT en attente)
//
static VOID
CompletePendingReadReports (PDEVICE_CONTEXT C, const ACCEL_INPUT_REPORT *Report)
{
  WDFREQUEST Request;
  WDFMEMORY Memory;

  for (;;) {
    NTSTATUS S;
    WdfSpinLockAcquire (C->StateLock);
    S = WdfIoQueueRetrieveNextRequest (C->ReportQueue, &Request);
    WdfSpinLockRelease (C->StateLock);
    if (!NT_SUCCESS (S)) {
      break;
    }
    if (NT_SUCCESS (WdfRequestRetrieveOutputMemory (Request, &Memory)) &&
        NT_SUCCESS (WdfMemoryCopyFromBuffer (Memory, 0, (PVOID)Report, sizeof (*Report)))) {
      C->ReportSentCount++;
      WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, sizeof (*Report));
    } else {
      WdfRequestComplete (Request, STATUS_BUFFER_TOO_SMALL);
    }
  }
}

static VOID
SampleAndUpdate (PDEVICE_CONTEXT C, UCHAR EventType, BOOLEAN NotifyPendingReaders)
{
  SHORT X = 0, Y = 0, Z = 0, Rx = 0, Ry = 0, Rz = 0;
  BOOLEAN Ok;
  ACCEL_INPUT_REPORT Rep;
  LONG MaxDelta;
  ULONGLONG Now = NowMs ();

  WdfWaitLockAcquire (C->I2cLock, NULL);
  if (!C->HardwareReady || !C->AccelReady) {
    WdfWaitLockRelease (C->I2cLock);
    return;
  }
  Ok = ReadBmaSample (C, &X, &Y, &Z, &Rx, &Ry, &Rz);
  WdfWaitLockRelease (C->I2cLock);

  RtlZeroMemory (&Rep, sizeof (Rep));
  Rep.ReportId = SENSOR_REPORT_ID;
  if (!Ok) {
    Rep.SensorState = SENS_STATE_ERROR;
    Rep.SensorEvent = SENS_EVENT_DATA_UPDATED;
    if ((C->PollCount++ < 5u) || ((Now - C->LastPeriodicLogMs) >= 30000ULL)) {
      C->LastPeriodicLogMs = Now;
      OsLog ("exynossens: echec lecture I2C3 BMA255");
    }
    WdfSpinLockAcquire (C->StateLock);
    C->LastReport = Rep;
    C->Feature.SensorState = SENS_STATE_ERROR;
    WdfSpinLockRelease (C->StateLock);
    return;
  }

  Rep.SensorState = SENS_STATE_READY;
  Rep.SensorEvent = EventType;
  Rep.AccelX      = X;
  Rep.AccelY      = Y;
  Rep.AccelZ      = Z;

  WdfSpinLockAcquire (C->StateLock);
  C->LastReport          = Rep;
  C->Feature.SensorState = SENS_STATE_READY;
  MaxDelta = AbsDiff16 (X, C->LastLogX);
  if (AbsDiff16 (Y, C->LastLogY) > MaxDelta) { MaxDelta = AbsDiff16 (Y, C->LastLogY); }
  if (AbsDiff16 (Z, C->LastLogZ) > MaxDelta) { MaxDelta = AbsDiff16 (Z, C->LastLogZ); }
  if (!C->HaveLastSample || (MaxDelta >= 250L) || ((Now - C->LastPeriodicLogMs) >= 30000ULL)) {
    C->HaveLastSample    = TRUE;
    C->LastLogX          = X;
    C->LastLogY          = Y;
    C->LastLogZ          = Z;
    C->LastPeriodicLogMs = Now;
    WdfSpinLockRelease (C->StateLock);
    OsLog ("exynossens: accel raw=(%d,%d,%d) win_mG=(%d,%d,%d) sent=%lu",
           (int)Rx, (int)Ry, (int)Rz, (int)X, (int)Y, (int)Z, C->ReportSentCount);
  } else {
    WdfSpinLockRelease (C->StateLock);
  }

  if (NotifyPendingReaders) {
    UCHAR RepState;
    UCHAR PwrState;
    WdfSpinLockAcquire (C->StateLock);
    RepState = C->Feature.ReportingState;
    PwrState = C->Feature.PowerState;
    WdfSpinLockRelease (C->StateLock);

    if ((RepState != REP_STATE_NO_EVENTS) && (PwrState == PWR_STATE_D0_FULL)) {
      CompletePendingReadReports (C, &Rep);
    }
  }
}

VOID
EvtPollTimer (WDFTIMER Timer)
{
  PDEVICE_CONTEXT C = GetCtx (WdfTimerGetParentObject (Timer));
  if (C->HardwareReady && C->AccelReady) {
    WdfWorkItemEnqueue (C->PollWorkItem);
  }
}

VOID
EvtPollWorkItem (WDFWORKITEM WorkItem)
{
  PDEVICE_CONTEXT C = GetCtx (WdfWorkItemGetParentObject (WorkItem));
  SampleAndUpdate (C, SENS_EVENT_DATA_UPDATED, TRUE);
}

static VOID
UpdatePollInterval (PDEVICE_CONTEXT C, ULONG RequestedMs)
{
  ULONG Clamped = RequestedMs;
  if (Clamped == 0u) { Clamped = DEFAULT_REPORT_INTERVAL_MS; }
  if (Clamped < MIN_REPORT_INTERVAL_MS) { Clamped = MIN_REPORT_INTERVAL_MS; }
  if (Clamped > MAX_REPORT_INTERVAL_MS) { Clamped = MAX_REPORT_INTERVAL_MS; }

  if (Clamped != C->CurrentIntervalMs) {
    C->CurrentIntervalMs = Clamped;
    if (C->HardwareReady && C->AccelReady) {
      WdfTimerStart (C->PollTimer, WDF_REL_TIMEOUT_IN_MS (Clamped));
    }
  }
}

//
// Gestionnaires IOCTL HID (mshidkmdf lower filter)
//
static NTSTATUS
CopyToOutput (WDFREQUEST Request, const VOID *Data, size_t Length)
{
  WDFMEMORY Memory;
  size_t Size = 0;
  NTSTATUS Status = WdfRequestRetrieveOutputMemory (Request, &Memory);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }
  (void)WdfMemoryGetBuffer (Memory, &Size);
  if (Size < Length) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  Status = WdfMemoryCopyFromBuffer (Memory, 0, (PVOID)Data, Length);
  if (NT_SUCCESS (Status)) {
    WdfRequestSetInformation (Request, Length);
  }
  return Status;
}

static NTSTATUS
GetHidXferPacket (WDFREQUEST Request, PHID_XFER_PACKET Packet, BOOLEAN IsOutputBuf)
{
  WDF_REQUEST_PARAMETERS Params;
  ULONG Len;
  PIRP Irp;

  WDF_REQUEST_PARAMETERS_INIT (&Params);
  WdfRequestGetParameters (Request, &Params);
  Len = IsOutputBuf ? Params.Parameters.DeviceIoControl.OutputBufferLength
                    : Params.Parameters.DeviceIoControl.InputBufferLength;
  if (Len < sizeof (HID_XFER_PACKET)) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  Irp = WdfRequestWdmGetIrp (Request);
  if ((Irp == NULL) || (Irp->UserBuffer == NULL)) {
    return STATUS_INVALID_PARAMETER;
  }
  RtlCopyMemory (Packet, Irp->UserBuffer, sizeof (HID_XFER_PACKET));
  return STATUS_SUCCESS;
}

static NTSTATUS
HandleGetString (WDFREQUEST Request)
{
  WDF_REQUEST_PARAMETERS Params;
  ULONG StrId;
  static const WCHAR MfgStr[]     = L"Samsung";
  static const WCHAR ProductStr[] = L"SM-T700 BMI055 Accelerometer";
  static const WCHAR SerialStr[]  = L"EXYN5021-0";
  const WCHAR *Src;
  size_t Bytes;

  WDF_REQUEST_PARAMETERS_INIT (&Params);
  WdfRequestGetParameters (Request, &Params);
  StrId = (ULONG)(ULONG_PTR)Params.Parameters.DeviceIoControl.Type3InputBuffer & 0xFFFFu;

  switch (StrId) {
    case HID_STRING_ID_IMANUFACTURER: Src = MfgStr;     Bytes = sizeof (MfgStr);     break;
    case HID_STRING_ID_IPRODUCT:      Src = ProductStr; Bytes = sizeof (ProductStr); break;
    case HID_STRING_ID_ISERIALNUMBER: Src = SerialStr;  Bytes = sizeof (SerialStr);  break;
    default: return STATUS_INVALID_PARAMETER;
  }
  return CopyToOutput (Request, Src, Bytes);
}

VOID
EvtInternalDeviceControl (WDFQUEUE Queue, WDFREQUEST Request, size_t Out, size_t In, ULONG Code)
{
  PDEVICE_CONTEXT C = GetCtx (WdfIoQueueGetDevice (Queue));
  HID_DEVICE_ATTRIBUTES Attr;
  HID_XFER_PACKET Packet;
  NTSTATUS Status;

  if (C->IoctlTraceCount < 25u) {
    C->IoctlTraceCount++;
    OsLog ("exynossens: ioctl #%lu code=0x%08lx (in=%Iu out=%Iu)", C->IoctlTraceCount, Code, In, Out);
  }

  switch (Code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
      Status = CopyToOutput (Request, &mHidDescriptor, sizeof (mHidDescriptor));
      break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
      Status = CopyToOutput (Request, mReportDescriptor, sizeof (mReportDescriptor));
      break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
      RtlZeroMemory (&Attr, sizeof (Attr));
      Attr.Size          = sizeof (Attr);
      Attr.VendorID      = SENS_VID;
      Attr.ProductID     = SENS_PID;
      Attr.VersionNumber = SENS_VER;
      Status = CopyToOutput (Request, &Attr, sizeof (Attr));
      break;

    case IOCTL_HID_GET_STRING:
      Status = HandleGetString (Request);
      break;

    case IOCTL_HID_READ_REPORT:
      WdfSpinLockAcquire (C->StateLock);
      Status = WdfRequestForwardToIoQueue (Request, C->ReportQueue);
      WdfSpinLockRelease (C->StateLock);
      if (NT_SUCCESS (Status)) {
        return;
      }
      break;

    case IOCTL_HID_GET_FEATURE:
      Status = GetHidXferPacket (Request, &Packet, TRUE);
      if (NT_SUCCESS (Status)) {
        if ((Packet.reportId != SENSOR_REPORT_ID) ||
            (Packet.reportBuffer == NULL) ||
            (Packet.reportBufferLen < sizeof (ACCEL_FEATURE_REPORT))) {
          Status = STATUS_BUFFER_TOO_SMALL;
        } else {
          ACCEL_FEATURE_REPORT Feat;
          WdfSpinLockAcquire (C->StateLock);
          Feat = C->Feature;
          WdfSpinLockRelease (C->StateLock);
          RtlCopyMemory (Packet.reportBuffer, &Feat, sizeof (Feat));
          WdfRequestSetInformation (Request, sizeof (Feat));
          Status = STATUS_SUCCESS;
        }
      }
      break;

    case IOCTL_HID_SET_FEATURE:
      Status = GetHidXferPacket (Request, &Packet, FALSE);
      if (NT_SUCCESS (Status)) {
        if ((Packet.reportId != SENSOR_REPORT_ID) ||
            (Packet.reportBuffer == NULL) ||
            (Packet.reportBufferLen < sizeof (ACCEL_FEATURE_REPORT))) {
          Status = STATUS_INVALID_BUFFER_SIZE;
        } else {
          const ACCEL_FEATURE_REPORT *InFeat = (const ACCEL_FEATURE_REPORT *)Packet.reportBuffer;
          ULONG NewInterval;
          WdfSpinLockAcquire (C->StateLock);
          if ((InFeat->ReportingState >= 1u) && (InFeat->ReportingState <= 6u)) {
            C->Feature.ReportingState = InFeat->ReportingState;
          }
          if ((InFeat->PowerState >= 1u) && (InFeat->PowerState <= 6u)) {
            C->Feature.PowerState = InFeat->PowerState;
          }
          C->Feature.ReportInterval       = InFeat->ReportInterval;
          C->Feature.ChangeSensitivityAbs = InFeat->ChangeSensitivityAbs;
          NewInterval = C->Feature.ReportInterval;
          WdfSpinLockRelease (C->StateLock);
          UpdatePollInterval (C, NewInterval);
          OsLog ("exynossens: SET_FEATURE rep=%u pwr=%u intv=%lu ms sens=%u",
                 (ULONG)C->Feature.ReportingState, (ULONG)C->Feature.PowerState,
                 NewInterval, (ULONG)C->Feature.ChangeSensitivityAbs);
          WdfRequestSetInformation (Request, sizeof (ACCEL_FEATURE_REPORT));
          Status = STATUS_SUCCESS;
        }
      }
      break;

    case IOCTL_HID_GET_INPUT_REPORT:
      Status = GetHidXferPacket (Request, &Packet, TRUE);
      if (NT_SUCCESS (Status)) {
        if ((Packet.reportId != SENSOR_REPORT_ID) ||
            (Packet.reportBuffer == NULL) ||
            (Packet.reportBufferLen < sizeof (ACCEL_INPUT_REPORT))) {
          Status = STATUS_BUFFER_TOO_SMALL;
        } else {
          ACCEL_INPUT_REPORT Rep;
          SampleAndUpdate (C, SENS_EVENT_POLL_RESPONSE, FALSE);
          WdfSpinLockAcquire (C->StateLock);
          Rep = C->LastReport;
          WdfSpinLockRelease (C->StateLock);
          RtlCopyMemory (Packet.reportBuffer, &Rep, sizeof (Rep));
          WdfRequestSetInformation (Request, sizeof (Rep));
          Status = STATUS_SUCCESS;
        }
      }
      break;

    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
    case IOCTL_HID_SET_OUTPUT_REPORT:
      Status = STATUS_SUCCESS;
      break;

    default:
      Status = STATUS_NOT_SUPPORTED;
      break;
  }

  WdfRequestComplete (Request, Status);
}

//
// Cycle de vie PnP / Alimentation KMDF
//
NTSTATUS
EvtPrepareHardware (WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  ULONG Count = WdfCmResourceListGetCount (Trans);
  PHYSICAL_ADDRESS I2cPa = { 0 }, CmuPa = { 0 }, GpioBPa = { 0 };
  SIZE_T I2cLen = 0x1000u;

  UNREFERENCED_PARAMETER (Raw);

  for (ULONG i = 0u; i < Count; i++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR D = WdfCmResourceListGetDescriptor (Trans, i);
    if ((D->Type == CmResourceTypeMemory) && (I2cPa.QuadPart == 0)) {
      I2cPa  = D->u.Memory.Start;
      I2cLen = (D->u.Memory.Length >= 0x100u) ? 0x1000u : 0x1000u;
    }
  }
  if (I2cPa.QuadPart == 0) {
    I2cPa.QuadPart = I2C3_PA;
  }
  CmuPa.QuadPart   = CMU_PERIC_PA;
  GpioBPa.QuadPart = GPIO_B_PA;

  C->I2cSize   = I2cLen;
  C->I2cBase   = (PUCHAR)MmMapIoSpace (I2cPa,   C->I2cSize, MmNonCached);
  C->CmuBase   = (PUCHAR)MmMapIoSpace (CmuPa,   0x1000u,    MmNonCached);
  C->GpioBBase = (PUCHAR)MmMapIoSpace (GpioBPa, 0x1000u,    MmNonCached);

  if ((C->I2cBase == NULL) || (C->CmuBase == NULL) || (C->GpioBBase == NULL)) {
    OsLog ("exynossens: echec MmMapIoSpace (%p %p %p)", C->I2cBase, C->CmuBase, C->GpioBBase);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  OsLog ("exynossens: PrepareHardware I2C3=0x%08lx OK", (ULONG)I2cPa.LowPart);
  return STATUS_SUCCESS;
}

NTSTATUS
EvtReleaseHardware (WDFDEVICE Device, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Trans);

  if (C->I2cBase != NULL) {
    MmUnmapIoSpace (C->I2cBase, C->I2cSize);
    C->I2cBase = NULL;
  }
  if (C->CmuBase != NULL) {
    MmUnmapIoSpace (C->CmuBase, 0x1000u);
    C->CmuBase = NULL;
  }
  if (C->GpioBBase != NULL) {
    MmUnmapIoSpace (C->GpioBBase, 0x1000u);
    C->GpioBBase = NULL;
  }
  return STATUS_SUCCESS;
}

NTSTATUS
EvtD0Entry (WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
  PDEVICE_CONTEXT C = GetCtx (Device);

  UNREFERENCED_PARAMETER (PreviousState);
  C->AxisMode = ReadAxisModeParam ();

  WdfWaitLockAcquire (C->I2cLock, NULL);
  I2c3HwInit (C);
  C->HardwareReady = TRUE;
  C->AccelReady    = ProbeAndInitSensors (C);
  WdfWaitLockRelease (C->I2cLock);

  WdfSpinLockAcquire (C->StateLock);
  C->Feature.ReportId             = SENSOR_REPORT_ID;
  C->Feature.ConnectionType       = CONN_TYPE_INTEGRATED;
  C->Feature.ReportingState       = REP_STATE_ALL_EVENTS;
  C->Feature.PowerState           = PWR_STATE_D0_FULL;
  C->Feature.SensorState          = C->AccelReady ? SENS_STATE_READY : SENS_STATE_ERROR;
  C->Feature.ReportInterval       = DEFAULT_REPORT_INTERVAL_MS;
  C->Feature.ChangeSensitivityAbs = DEFAULT_SENSITIVITY_MG;
  C->Feature.RangeMax             = RANGE_MAX_MG;
  C->Feature.RangeMin             = RANGE_MIN_MG;
  C->LastReport.ReportId          = SENSOR_REPORT_ID;
  C->LastReport.SensorState       = C->Feature.SensorState;
  C->LastReport.SensorEvent       = SENS_EVENT_DATA_UPDATED;
  C->HaveLastSample               = FALSE;
  C->CurrentIntervalMs            = DEFAULT_REPORT_INTERVAL_MS;
  WdfSpinLockRelease (C->StateLock);

  if (!C->AccelReady) {
    OsLog ("exynossens: D0Entry echec capteur BMA255");
    return STATUS_SUCCESS; // laisser SensorsHid exposer SensorState=Error sans bloquer PnP
  }

  SampleAndUpdate (C, SENS_EVENT_DATA_UPDATED, FALSE);
  WdfTimerStart (C->PollTimer, WDF_REL_TIMEOUT_IN_MS (C->CurrentIntervalMs));
  OsLog ("exynossens: D0Entry pret (AxisMode=%lu interval=%lu ms)", C->AxisMode, C->CurrentIntervalMs);
  return STATUS_SUCCESS;
}

NTSTATUS
EvtD0Exit (WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
  PDEVICE_CONTEXT C = GetCtx (Device);

  UNREFERENCED_PARAMETER (TargetState);
  C->HardwareReady = FALSE;
  (void)WdfTimerStop (C->PollTimer, TRUE);
  WdfWorkItemFlush (C->PollWorkItem);

  WdfWaitLockAcquire (C->I2cLock, NULL);
  if (C->AccelReady && (C->I2cBase != NULL)) {
    (void)I2c3WriteReg (C, BMA255_ADDR, BMA255_REG_MODE_CTRL, BMA255_MODE_SUSPEND);
  }
  C->AccelReady = FALSE;
  WdfWaitLockRelease (C->I2cLock);

  OsLog ("exynossens: D0Exit (rapports envoyes=%lu)", C->ReportSentCount);
  return STATUS_SUCCESS;
}

NTSTATUS
EvtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
  WDF_OBJECT_ATTRIBUTES Attr, LockAttr, TimerAttr, WiAttr;
  WDF_IO_QUEUE_CONFIG QueueCfg;
  WDF_TIMER_CONFIG TimerCfg;
  WDF_WORKITEM_CONFIG WiCfg;
  WDFDEVICE Dev;
  WDFQUEUE DefQueue;
  PDEVICE_CONTEXT C;
  NTSTATUS S;

  UNREFERENCED_PARAMETER (Driver);

  WdfFdoInitSetFilter (Init);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
  Pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
  Pnp.EvtDeviceD0Entry         = EvtD0Entry;
  Pnp.EvtDeviceD0Exit          = EvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attr, DEVICE_CONTEXT);
  S = WdfDeviceCreate (&Init, &Attr, &Dev);
  if (!NT_SUCCESS (S)) {
    OsLog ("exynossens: WdfDeviceCreate echec 0x%08lx", (ULONG)S);
    return S;
  }

  C = GetCtx (Dev);
  RtlZeroMemory (C, sizeof (*C));
  C->Device = Dev;

  WDF_OBJECT_ATTRIBUTES_INIT (&LockAttr);
  LockAttr.ParentObject = Dev;
  S = WdfWaitLockCreate (&LockAttr, &C->I2cLock);
  if (!NT_SUCCESS (S)) { return S; }
  S = WdfSpinLockCreate (&LockAttr, &C->StateLock);
  if (!NT_SUCCESS (S)) { return S; }

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (&QueueCfg, WdfIoQueueDispatchParallel);
  QueueCfg.EvtIoInternalDeviceControl = EvtInternalDeviceControl;
  S = WdfIoQueueCreate (Dev, &QueueCfg, WDF_NO_OBJECT_ATTRIBUTES, &DefQueue);
  if (!NT_SUCCESS (S)) { return S; }

  WDF_IO_QUEUE_CONFIG_INIT (&QueueCfg, WdfIoQueueDispatchManual);
  QueueCfg.PowerManaged = WdfFalse;
  S = WdfIoQueueCreate (Dev, &QueueCfg, WDF_NO_OBJECT_ATTRIBUTES, &C->ReportQueue);
  if (!NT_SUCCESS (S)) { return S; }

  WDF_TIMER_CONFIG_INIT_PERIODIC (&TimerCfg, EvtPollTimer, DEFAULT_REPORT_INTERVAL_MS);
  TimerCfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT (&TimerAttr);
  TimerAttr.ParentObject = Dev;
  S = WdfTimerCreate (&TimerCfg, &TimerAttr, &C->PollTimer);
  if (!NT_SUCCESS (S)) { return S; }

  WDF_WORKITEM_CONFIG_INIT (&WiCfg, EvtPollWorkItem);
  WiCfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT (&WiAttr);
  WiAttr.ParentObject = Dev;
  S = WdfWorkItemCreate (&WiCfg, &WiAttr, &C->PollWorkItem);
  if (!NT_SUCCESS (S)) { return S; }

  OsLog ("exynossens: EvtDeviceAdd OK (desc=%Iu o)", sizeof (mReportDescriptor));
  return STATUS_SUCCESS;
}

static VOID
EvtDriverUnload (WDFDRIVER Driver)
{
  UNREFERENCED_PARAMETER (Driver);
  if (mOsLog != NULL) {
    MmUnmapIoSpace ((PVOID)mOsLog, OS_LOG_SIZE);
    mOsLog = NULL;
  }
}

NTSTATUS
DriverEntry (PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
  WDF_DRIVER_CONFIG Cfg;
  NTSTATUS S;

  OsLogInit ();
  WDF_DRIVER_CONFIG_INIT (&Cfg, EvtDeviceAdd);
  Cfg.EvtDriverUnload = EvtDriverUnload;
  S = WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
  OsLog ("exynossens: DriverEntry -> 0x%08lx", (ULONG)S);
  return S;
}
