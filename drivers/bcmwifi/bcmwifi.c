/** @file
  bcmwifi — Milestone J1 probe driver for Broadcom BCM4354 (SDIO on dw_mmc1)
  on Samsung Galaxy Tab S 8.4 Wi-Fi (SM-T700 / Exynos 5420), Windows RT 8.1.

  ACPI: _HID EXYN5009 (WLAN in Dsdt.asl), Memory32Fixed 0x12210000 (dw_mmc1),
        GSI 108 (SPI 76, in-band SDIO IRQ).

  Milestone J1 scope:
    1. Probe S2MPS11 PMIC over HSI2C3 (0x12CD0000, addr 0x66): log ID, LDO2,
       and RTC_CTRL (0x0B); enable S2MPS11_CLK_BT (bit 2 = 0x04, 32.768 kHz).
    2. Power-cycle BCM4354 via WLAN_EN = GPY7(7) and route GPC1(0,1,3..6) to
       SDIO function 2 with pull-up on CMD/DAT.
    3. Gate & clock dw_mmc1 (sclk_mmc1 = CPLL / 1 -> 166.5 MHz CIU, 400 kHz
       1-bit SDIO bus).
    4. Enumerate SDIO card (CMD0 -> CMD5 -> CMD3 -> CMD7), read F0 CCCR & CIS
       MANFID (expected VID 0x02D0 / PID 0x4354), enable F1, request ALP clock,
       map SiliconBackplane window 0x18000000, and read ChipID (0x4354) via
       CMD52 and CMD53 (IDMAC).
    5. Log all findings to OsLog (0x9E090000) and Device Parameters registry.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>

#define OSLOG_GLOBAL
#include "oslog.h"
#include "bcm4354_j1.h"
#include "dwmmc_sdio.h"

//
// Set to 0 if S2MPS11_REG_RTC_CTRL (0x0B) should only be read, never written.
//
#define BCMWIFI_ENABLE_PMIC_32K   1

//
// Hardware physical addresses (Exynos 5420 / SM-T700)
//
#define DWMCI1_DEFAULT_PHYS       0x12210000u
#define DWMCI1_DEFAULT_SIZE       0x1000u
#define DWMCI_SDR_TIMING          0x03040000u
#define CLKSEL_CIU_DIV(x)         ((((x) >> 24) & 0x7u) + 1u)

#define CMU_FSYS_PHYS             0x10020000u
#define CMU_FSYS_SIZE             0x1000u
#define CLK_CPLL_CON0             0x120u
#define CLK_DPLL_CON0             0x128u
#define CLK_EPLL_CON0             0x130u
#define CLK_RPLL_CON0             0x140u
#define CLK_IPLL_CON0             0x150u
#define CLK_SPLL_CON0             0x160u
#define CLK_MPLL_CON0             0x180u
#define CLK_SRC_FSYS              0x244u
#define CLK_SRC_MASK_FSYS         0x340u
#define CLK_DIV_FSYS1             0x54Cu
#define CLK_DIV_STAT_FSYS1        0x64Cu
#define CLK_GATE_IP_FSYS          0x944u
#define CLK_GATE_IP_PERIC         0x950u

#define XXTI_HZ                   24000000u
#define MUX_SRC_CPLL              1u
#define MMC1_MUX_SHIFT            12u
#define MMC1_DIV_SHIFT            10u
#define MMC1_GATE_BIT             13u
#define HSI2C3_GATE_BIT           (1u << 13)

//
// GPIO banks:
//   - GPY7(7) = WLAN_EN in GPIO_RT (0x13400000 + 0x000)
//   - GPC1(0,1,3..6) = SDIO1 pins in GPIO_T (0x13410000 + 0x020)
//   - GPB2(2,3) = HSI2C3 SDA/SCL in GPIO_B (0x14010000 + 0x0A0)
//
#define GPIO_RT_PHYS              0x13400000u
#define GPIO_RT_SIZE              0x1000u
#define GPY7_CON                  0x000u
#define GPY7_DAT                  0x004u
#define GPY7_PUD                  0x008u
#define WLAN_EN_PIN               7u

#define GPIO_T_PHYS               0x13410000u
#define GPIO_T_SIZE               0x1000u
#define GPC1_CON                  0x020u
#define GPC1_PUD                  0x028u
#define GPC1_DRV                  0x02Cu

#define GPIO_B_PHYS               0x14010000u
#define GPIO_B_SIZE               0x1000u
#define GPB2_CON                  0x0A0u
#define GPB2_PUD                  0x0A8u

#define GPIO_FUNC_INPUT           0u
#define GPIO_FUNC_OUTPUT          1u
#define GPIO_FUNC_SDIO            2u
#define GPIO_PULL_NONE            0u
#define GPIO_PULL_UP              3u
#define DRV_LV3                   1u
#define DRV_LV4                   3u

//
// HSI2C3 -> S2MPS11 PMIC (0x66)
//
#define HSI2C3_PHYS               0x12CD0000u
#define HSI2C3_SIZE               0x1000u
#define HSI2C_CTL                 0x00u
#define HSI2C_FIFO_CTL            0x04u
#define HSI2C_TRAILING_CTL        0x08u
#define HSI2C_INT_ENABLE          0x20u
#define HSI2C_FIFO_STATUS         0x30u
#define HSI2C_TX_DATA             0x34u
#define HSI2C_RX_DATA             0x38u
#define HSI2C_CONF                0x40u
#define HSI2C_AUTO_CONFIG         0x44u
#define HSI2C_TIMEOUT             0x48u
#define HSI2C_TRANS_STATUS        0x50u
#define HSI2C_TIMING_FS1          0x60u
#define HSI2C_TIMING_FS2          0x64u
#define HSI2C_TIMING_FS3          0x68u
#define HSI2C_TIMING_SLA          0x6Cu
#define HSI2C_ADDR                0x70u

#define S2MPS11_I2C_ADDR          0x66u
#define S2MPS11_REG_ID            0x00u
#define S2MPS11_REG_RTC_CTRL      0x0Bu  // revue Claude 13/12 : enum s2mps11_reg mainline = 11 (0x0C = CTRL1 !)
#define S2MPS11_CLK_BT_BIT        (1u << 2)
#define S2MPS11_REG_LDO2_CTRL     0x3Eu

typedef struct _BCM_DEVICE_CONTEXT {
  WDFDEVICE     Device;
  WDFKEY        RegKey;
  WDFWORKITEM   ProbeWork;
  PUCHAR        DwmciBase;
  ULONG         DwmciSize;
  PUCHAR        CmuBase;
  PUCHAR        GpioRtBase;
  PUCHAR        GpioTBase;
  PUCHAR        GpioBBase;
  PUCHAR        HsI2c3Base;
  DW_SDIO_HOST  Sdio;
  BOOLEAN       SdioInited;
} BCM_DEVICE_CONTEXT, *PBCM_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (BCM_DEVICE_CONTEXT, GetBcmCtx)

DRIVER_INITIALIZE                 DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD         BcmEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE   BcmEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE   BcmEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY           BcmEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT            BcmEvtD0Exit;
EVT_WDF_WORKITEM                  BcmProbeWorker;

static __inline ULONG
RegRd (
  IN PUCHAR  Page,
  IN ULONG   Offset
  )
{
  return READ_REGISTER_ULONG ((volatile ULONG *)(Page + Offset));
}

static __inline VOID
RegWr (
  IN PUCHAR  Page,
  IN ULONG   Offset,
  IN ULONG   Value
  )
{
  WRITE_REGISTER_ULONG ((volatile ULONG *)(Page + Offset), Value);
}

static __inline VOID
RegOr (
  IN PUCHAR  Page,
  IN ULONG   Offset,
  IN ULONG   Value
  )
{
  RegWr (Page, Offset, RegRd (Page, Offset) | Value);
}

static VOID
SleepMs (
  IN ULONG  Ms
  )
{
  LARGE_INTEGER  Interval;

  Interval.QuadPart = -(LONGLONG)Ms * 10000ll;
  KeDelayExecutionThread (KernelMode, FALSE, &Interval);
}

static VOID
RegWriteDword (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN PCWSTR               Name,
  IN ULONG                Value
  )
{
  UNICODE_STRING  UniName;

  if (Ctx->RegKey == NULL) {
    return;
  }
  RtlInitUnicodeString (&UniName, Name);
  WdfRegistryAssignULong (Ctx->RegKey, &UniName, Value);
}

static VOID
GpioSetCon (
  IN PUCHAR  Page,
  IN ULONG   Offset,
  IN ULONG   Pin,
  IN ULONG   Func
  )
{
  ULONG  Val = RegRd (Page, Offset);

  Val &= ~(0xFu << (Pin * 4u));
  Val |= (Func & 0xFu) << (Pin * 4u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetPud (
  IN PUCHAR  Page,
  IN ULONG   Offset,
  IN ULONG   Pin,
  IN ULONG   Pull
  )
{
  ULONG  Val = RegRd (Page, Offset);

  Val &= ~(0x3u << (Pin * 2u));
  Val |= (Pull & 0x3u) << (Pin * 2u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetDrv (
  IN PUCHAR  Page,
  IN ULONG   Offset,
  IN ULONG   Pin,
  IN ULONG   Level
  )
{
  ULONG  Val = RegRd (Page, Offset);

  Val &= ~(0x3u << (Pin * 2u));
  Val |= (Level & 0x3u) << (Pin * 2u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetDat (
  IN PUCHAR   Page,
  IN ULONG    Offset,
  IN ULONG    Pin,
  IN BOOLEAN  High
  )
{
  ULONG  Val = RegRd (Page, Offset);

  if (High) {
    Val |= (1u << Pin);
  } else {
    Val &= ~(1u << Pin);
  }
  RegWr (Page, Offset, Val);
}

//
// ---------------------------------------------------------------------------
// HSI2C3 -> S2MPS11 PMIC helpers (matches CpuFreqDxe.c / DwMmcHcDxe.c)
// ---------------------------------------------------------------------------
//
static VOID
HsI2c3Init (
  IN PBCM_DEVICE_CONTEXT  Ctx
  )
{
  ULONG   Filter;
  ULONG   Temp0;
  ULONG   Temp1;
  ULONG   Temp2 = 0;
  ULONG   Div;
  ULONG   SclL;
  ULONG   Val;
  PUCHAR  H = Ctx->HsI2c3Base;

  RegOr (Ctx->CmuBase, CLK_GATE_IP_PERIC, HSI2C3_GATE_BIT);

  Val = RegRd (Ctx->GpioBBase, GPB2_CON);
  Val = (Val & ~(0xFFu << 8)) | (0x33u << 8);
  RegWr (Ctx->GpioBBase, GPB2_CON, Val);

  Val = RegRd (Ctx->GpioBBase, GPB2_PUD);
  Val = (Val & ~(0xFu << 4)) | (0xFu << 4);
  RegWr (Ctx->GpioBBase, GPB2_PUD, Val);

  RegOr (H, HSI2C_CTL, (1u << 31));
  RegWr (H, HSI2C_CTL, RegRd (H, HSI2C_CTL) & ~(1u << 31));

  RegOr (H, HSI2C_CONF, (0x7u << 16));
  RegWr (H, HSI2C_CTL, (1u << 0) | (1u << 3));
  RegWr (H, HSI2C_TRAILING_CTL, 0xFu);
  RegWr (H, HSI2C_INT_ENABLE, 0u);

  Filter = (RegRd (H, HSI2C_CONF) >> 16) & 0x7u;
  Temp0  = (66600000u / 400000u) - 8u - (2u * Filter);
  for (Div = 0; Div < 256u; Div++) {
    Temp1 = Temp0 / (Div + 1u);
    if (Temp1 < 128u) {
      Temp2 = Temp1 - 2u;
      break;
    }
  }
  SclL = Temp2 / 2u;
  RegWr (H, HSI2C_TIMING_FS1, (SclL << 24) | (SclL << 16) | (SclL << 8));
  RegWr (H, HSI2C_TIMING_FS2, ((SclL / 2u) << 24) | (SclL << 8) | SclL);
  RegWr (H, HSI2C_TIMING_FS3, (Div << 16) | Temp2);
  RegWr (H, HSI2C_TIMING_SLA, SclL / 2u);
}

static NTSTATUS
HsI2c3Xfer (
  IN  PBCM_DEVICE_CONTEXT  Ctx,
  IN  UCHAR                Addr,
  IN  BOOLEAN              IsRead,
  IN  BOOLEAN              Stop,
  IN OUT PUCHAR            Buf,
  IN  ULONG                Len
  )
{
  PUCHAR  H = Ctx->HsI2c3Base;
  ULONG   Ctl;
  ULONG   Auto;
  ULONG   Fifo;
  ULONG   Trans;
  ULONG   Idx = 0;
  ULONG   Waited = 0;

  RegWr (H, HSI2C_TIMEOUT, RegRd (H, HSI2C_TIMEOUT) & ~(1u << 31));
  RegWr (H, HSI2C_FIFO_CTL, (1u << 0) | (1u << 1) | (0x20u << 16) | (0x20u << 4));

  Ctl = RegRd (H, HSI2C_CTL) & ~((1u << 6) | (1u << 7));
  Ctl |= IsRead ? (1u << 6) : (1u << 7);

  Auto = RegRd (H, HSI2C_AUTO_CONFIG) & ~((1u << 16) | (1u << 17) | 0xFFFFu);
  if (IsRead) {
    Auto |= (1u << 16);
  }
  if (Stop) {
    Auto |= (1u << 17);
  }
  Auto |= Len;

  RegWr (H, HSI2C_ADDR, ((ULONG)Addr & 0x7Fu) << 10);
  RegWr (H, HSI2C_CTL, Ctl);
  RegWr (H, HSI2C_AUTO_CONFIG, Auto);
  RegWr (H, HSI2C_AUTO_CONFIG, Auto | (1u << 31));

  if (IsRead) {
    while (Idx < Len) {
      if ((RegRd (H, HSI2C_FIFO_STATUS) & (1u << 24)) == 0) {
        Buf[Idx++] = (UCHAR)RegRd (H, HSI2C_RX_DATA);
        continue;
      }
      if (Waited++ >= 50000u) {
        return STATUS_IO_TIMEOUT;
      }
      KeStallExecutionProcessor (1);
    }
    return STATUS_SUCCESS;
  }

  while (Idx < Len) {
    if ((RegRd (H, HSI2C_FIFO_STATUS) & 0x7Fu) < 64u) {
      RegWr (H, HSI2C_TX_DATA, Buf[Idx++]);
      continue;
    }
    if (Waited++ >= 50000u) {
      return STATUS_IO_TIMEOUT;
    }
    KeStallExecutionProcessor (1);
  }

  for (Waited = 0; Waited < 50000u; Waited++) {
    Fifo  = RegRd (H, HSI2C_FIFO_STATUS);
    Trans = RegRd (H, HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100u) && ((Trans == 0u) || (!Stop && (Trans == 0x20000u)))) {
      return STATUS_SUCCESS;
    }
    KeStallExecutionProcessor (1);
  }
  return STATUS_IO_TIMEOUT;
}

static NTSTATUS
S2mps11ReadReg (
  IN  PBCM_DEVICE_CONTEXT  Ctx,
  IN  UCHAR                Reg,
  OUT PUCHAR               Val
  )
{
  NTSTATUS  Status;
  UCHAR     Tx = Reg;

  Status = HsI2c3Xfer (Ctx, S2MPS11_I2C_ADDR, FALSE, FALSE, &Tx, 1u);
  if (!NT_SUCCESS (Status)) {
    HsI2c3Init (Ctx);
    return Status;
  }
  Status = HsI2c3Xfer (Ctx, S2MPS11_I2C_ADDR, TRUE, TRUE, Val, 1u);
  if (!NT_SUCCESS (Status)) {
    HsI2c3Init (Ctx);
  }
  return Status;
}

#if BCMWIFI_ENABLE_PMIC_32K
static NTSTATUS
S2mps11WriteReg (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN UCHAR                Reg,
  IN UCHAR                Val
  )
{
  NTSTATUS  Status;
  UCHAR     Tx[2];

  Tx[0] = Reg;
  Tx[1] = Val;
  Status = HsI2c3Xfer (Ctx, S2MPS11_I2C_ADDR, FALSE, TRUE, Tx, 2u);
  if (!NT_SUCCESS (Status)) {
    HsI2c3Init (Ctx);
  }
  return Status;
}
#endif

static VOID
ConfigurePmic32k (
  IN PBCM_DEVICE_CONTEXT  Ctx
  )
{
  NTSTATUS  Status;
  UCHAR     PmicId = 0;
  UCHAR     RtcPre = 0;
  UCHAR     RtcPost = 0;
  UCHAR     Ldo2 = 0;

  HsI2c3Init (Ctx);
  Status = S2mps11ReadReg (Ctx, S2MPS11_REG_ID, &PmicId);
  if (!NT_SUCCESS (Status) || (PmicId == 0u) || (PmicId == 0xFFu)) {
    OsLog ("bcmwifi: PMIC probe failed (id=0x%02x st=0x%08lx)", PmicId, Status);
    RegWriteDword (Ctx, L"PmicId", PmicId);
    return;
  }

  S2mps11ReadReg (Ctx, S2MPS11_REG_RTC_CTRL, &RtcPre);
  S2mps11ReadReg (Ctx, S2MPS11_REG_LDO2_CTRL, &Ldo2);
  RtcPost = RtcPre;

#if BCMWIFI_ENABLE_PMIC_32K
  if ((RtcPre & S2MPS11_CLK_BT_BIT) == 0) {
    UCHAR  Target = (UCHAR)(RtcPre | S2MPS11_CLK_BT_BIT);
    Status = S2mps11WriteReg (Ctx, S2MPS11_REG_RTC_CTRL, Target);
    SleepMs (2);
    if (NT_SUCCESS (Status)) {
      S2mps11ReadReg (Ctx, S2MPS11_REG_RTC_CTRL, &RtcPost);
    }
  }
#endif

  RegWriteDword (Ctx, L"PmicId", PmicId);
  RegWriteDword (Ctx, L"RtcCtrlPre", RtcPre);
  RegWriteDword (Ctx, L"RtcCtrlPost", RtcPost);
  RegWriteDword (Ctx, L"Ldo2Ctrl", Ldo2);
  OsLog ("bcmwifi: PMIC ID=0x%02x RTC_CTRL=0x%02x->0x%02x LDO2=0x%02x",
         PmicId, RtcPre, RtcPost, Ldo2);
}

//
// ---------------------------------------------------------------------------
// Board pins and CMU clocks for dw_mmc1 / BCM4354
// ---------------------------------------------------------------------------
//
static VOID
SdioPinsConfig (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN BOOLEAN              EnableSdio
  )
{
  static const ULONG  Pins[] = { 0, 1, 3, 4, 5, 6 };
  ULONG               Idx;

  for (Idx = 0; Idx < RTL_NUMBER_OF (Pins); Idx++) {
    ULONG  Pin = Pins[Idx];

    GpioSetCon (Ctx->GpioTBase, GPC1_CON, Pin, EnableSdio ? GPIO_FUNC_SDIO : GPIO_FUNC_INPUT);
    if (EnableSdio) {
      // CLK (pin 0): no pull, LV4 drive; CMD/DAT: pull-up, LV3 drive.
      GpioSetPud (Ctx->GpioTBase, GPC1_PUD, Pin, (Pin == 0u) ? GPIO_PULL_NONE : GPIO_PULL_UP);
      GpioSetDrv (Ctx->GpioTBase, GPC1_DRV, Pin, (Pin == 0u) ? DRV_LV4 : DRV_LV3);
    } else {
      GpioSetPud (Ctx->GpioTBase, GPC1_PUD, Pin, GPIO_PULL_NONE);
    }
  }
}

static VOID
WlanPowerSet (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN BOOLEAN              On
  )
{
  GpioSetCon (Ctx->GpioRtBase, GPY7_CON, WLAN_EN_PIN, GPIO_FUNC_OUTPUT);
  GpioSetPud (Ctx->GpioRtBase, GPY7_PUD, WLAN_EN_PIN, GPIO_PULL_NONE);
  GpioSetDat (Ctx->GpioRtBase, GPY7_DAT, WLAN_EN_PIN, On);
}

static VOID
WlanBoardReset (
  IN PBCM_DEVICE_CONTEXT  Ctx
  )
{
  // Tri-state SDIO lines while WLAN_EN is low to avoid back-powering the chip.
  SdioPinsConfig (Ctx, FALSE);
  WlanPowerSet (Ctx, FALSE);
  SleepMs (50);

  SdioPinsConfig (Ctx, TRUE);
  WlanPowerSet (Ctx, TRUE);
  SleepMs (150);
}

static ULONG
CmuPllRate (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN ULONG                ConOffset
  )
{
  ULONG  Reg = RegRd (Ctx->CmuBase, ConOffset);
  ULONG  Mdiv;
  ULONG  Pdiv;
  ULONG  Sdiv;

  if ((Reg & (1u << 31)) == 0) {
    return 0;
  }
  Mdiv = (Reg >> 16) & 0x3FFu;
  Pdiv = (Reg >> 8) & 0x3Fu;
  Sdiv = Reg & 0x7u;
  if (Pdiv == 0) {
    return 0;
  }
  return (ULONG)(((ULONGLONG)XXTI_HZ * Mdiv) / (Pdiv << Sdiv));
}

static ULONG
CmuMuxSourceRate (
  IN PBCM_DEVICE_CONTEXT  Ctx,
  IN ULONG                Source
  )
{
  static const ULONG  PllOffsets[] = {
    0u, CLK_CPLL_CON0, CLK_DPLL_CON0, CLK_MPLL_CON0,
    CLK_SPLL_CON0, CLK_IPLL_CON0, CLK_EPLL_CON0, CLK_RPLL_CON0
  };

  if (Source == 0u) {
    return XXTI_HZ;
  }
  return (Source < RTL_NUMBER_OF (PllOffsets)) ? CmuPllRate (Ctx, PllOffsets[Source]) : 0u;
}

static ULONG
Mmc1ClockInit (
  IN PBCM_DEVICE_CONTEXT  Ctx
  )
{
  ULONG  Reg;
  ULONG  Retry;
  ULONG  Source;
  ULONG  Div;
  ULONG  Rate;

  RegOr (Ctx->CmuBase, CLK_GATE_IP_FSYS, 1u << MMC1_GATE_BIT);
  RegOr (Ctx->CmuBase, CLK_SRC_MASK_FSYS, 1u << MMC1_MUX_SHIFT);

  if (CmuPllRate (Ctx, CLK_CPLL_CON0) != 0) {
    Reg = RegRd (Ctx->CmuBase, CLK_SRC_FSYS);
    Reg &= ~(0x7u << MMC1_MUX_SHIFT);
    Reg |= (MUX_SRC_CPLL << MMC1_MUX_SHIFT);
    RegWr (Ctx->CmuBase, CLK_SRC_FSYS, Reg);

    RegWr (Ctx->CmuBase, CLK_DIV_FSYS1,
           RegRd (Ctx->CmuBase, CLK_DIV_FSYS1) & ~(0x3FFu << MMC1_DIV_SHIFT));

    for (Retry = 0; Retry < 1000u; Retry++) {
      if ((RegRd (Ctx->CmuBase, CLK_DIV_STAT_FSYS1) & (1u << MMC1_DIV_SHIFT)) == 0) {
        break;
      }
      KeStallExecutionProcessor (10);
    }
  }

  Source = (RegRd (Ctx->CmuBase, CLK_SRC_FSYS) >> MMC1_MUX_SHIFT) & 0x7u;
  Div    = ((RegRd (Ctx->CmuBase, CLK_DIV_FSYS1) >> MMC1_DIV_SHIFT) & 0x3FFu) + 1u;
  Rate   = CmuMuxSourceRate (Ctx, Source) / Div;
  if (Rate == 0) {
    Rate = 166500000u * CLKSEL_CIU_DIV (DWMCI_SDR_TIMING);
  }
  return Rate / CLKSEL_CIU_DIV (DWMCI_SDR_TIMING);
}

//
// ---------------------------------------------------------------------------
// SDIO / BCM4354 Milestone J1 sequence
// ---------------------------------------------------------------------------
//
static NTSTATUS
ReadCisManfid (
  IN  PDW_SDIO_HOST  Host,
  OUT PUSHORT        VendorId,
  OUT PUSHORT        DeviceId
  )
{
  NTSTATUS  Status;
  UCHAR     PtrBytes[3];
  ULONG     CisPtr;
  ULONG     Limit = 256u;
  UCHAR     Code = 0;
  UCHAR     Len = 0;
  UCHAR     Manfid[4];
  ULONG     Idx;

  *VendorId = 0;
  *DeviceId = 0;

  for (Idx = 0; Idx < 3u; Idx++) {
    Status = DwSdioCmd52 (Host, FALSE, 0u, SDIO_CCCR_CIS_PTR0 + Idx, &PtrBytes[Idx], NULL);
    if (!NT_SUCCESS (Status)) {
      return Status;
    }
  }
  CisPtr = (ULONG)PtrBytes[0] | ((ULONG)PtrBytes[1] << 8) | ((ULONG)PtrBytes[2] << 16);
  if ((CisPtr < 0x1000u) || (CisPtr > 0x1FF00u)) {
    return STATUS_DEVICE_DATA_ERROR;
  }

  while (Limit > 0) {
    Status = DwSdioCmd52 (Host, FALSE, 0u, CisPtr++, &Code, NULL);
    if (!NT_SUCCESS (Status)) {
      return Status;
    }
    if (Code == SDIO_CISTPL_END) {
      return STATUS_NOT_FOUND;
    }
    if (Code == SDIO_CISTPL_NULL) {
      Limit--;
      continue;
    }
    Status = DwSdioCmd52 (Host, FALSE, 0u, CisPtr++, &Len, NULL);
    if (!NT_SUCCESS (Status)) {
      return Status;
    }
    if ((Code == SDIO_CISTPL_MANFID) && (Len >= 4u)) {
      for (Idx = 0; Idx < 4u; Idx++) {
        Status = DwSdioCmd52 (Host, FALSE, 0u, CisPtr + Idx, &Manfid[Idx], NULL);
        if (!NT_SUCCESS (Status)) {
          return Status;
        }
      }
      *VendorId = (USHORT)Manfid[0] | ((USHORT)Manfid[1] << 8);
      *DeviceId = (USHORT)Manfid[2] | ((USHORT)Manfid[3] << 8);
      return STATUS_SUCCESS;
    }
    CisPtr += Len;
    if (Limit <= (ULONG)Len + 2u) {
      break;
    }
    Limit -= (ULONG)Len + 2u;
  }
  return STATUS_NOT_FOUND;
}

static NTSTATUS
SetBackplaneWindow (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          BaseAddr
  )
{
  NTSTATUS  Status;
  UCHAR     Low  = (UCHAR)((BaseAddr >> 8) & 0x80u);
  UCHAR     Mid  = (UCHAR)((BaseAddr >> 16) & 0xFFu);
  UCHAR     High = (UCHAR)((BaseAddr >> 24) & 0xFFu);

  Status = DwSdioCmd52 (Host, TRUE, 1u, SBSDIO_FUNC1_SBADDRLOW, &Low, NULL);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }
  Status = DwSdioCmd52 (Host, TRUE, 1u, SBSDIO_FUNC1_SBADDRMID, &Mid, NULL);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }
  return DwSdioCmd52 (Host, TRUE, 1u, SBSDIO_FUNC1_SBADDRHIGH, &High, NULL);
}

static NTSTATUS
ReadBackplane32ViaCmd52 (
  IN  PDW_SDIO_HOST  Host,
  IN  ULONG          Offset,
  OUT PULONG         Value
  )
{
  NTSTATUS  Status;
  UCHAR     Byte;
  ULONG     Result = 0;
  ULONG     Idx;

  for (Idx = 0; Idx < 4u; Idx++) {
    Status = DwSdioCmd52 (Host, FALSE, 1u, (Offset & SBSDIO_SB_OFT_ADDR_MASK) + Idx, &Byte, NULL);
    if (!NT_SUCCESS (Status)) {
      return Status;
    }
    Result |= ((ULONG)Byte << (Idx * 8u));
  }
  *Value = Result;
  return STATUS_SUCCESS;
}

static NTSTATUS
RunMilestoneJ1 (
  IN PBCM_DEVICE_CONTEXT  Ctx
  )
{
  NTSTATUS  Status;
  ULONG     CiuHz;
  ULONG     Resp = 0;
  ULONG     Ocr;
  ULONG     Tries;
  USHORT    Rca = 0;
  UCHAR     CccrRev = 0;
  UCHAR     SdRev = 0;
  UCHAR     Caps = 0;
  UCHAR     IoEx = 0;
  UCHAR     IoRx = 0;
  UCHAR     Csr = 0;
  UCHAR     AbortVal = SDIO_ABORT_RESET;
  USHORT    Vid = 0;
  USHORT    Pid = 0;
  ULONG     ChipIdReg = 0;
  ULONG     ChipId53 = 0;
  USHORT    ChipId = 0;
  UCHAR     ChipRev = 0;

  RegWriteDword (Ctx, L"Step", 1u);
  ConfigurePmic32k (Ctx);

  RegWriteDword (Ctx, L"Step", 2u);
  WlanBoardReset (Ctx);
  CiuHz = Mmc1ClockInit (Ctx);
  OsLog ("bcmwifi: GPY7(7) reset OK, sclk_mmc1=%lu Hz", CiuHz);

  Status = DwSdioInit (&Ctx->Sdio, Ctx->DwmciBase, CiuHz);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: DwSdioInit failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  Ctx->SdioInited = TRUE;

  // Step 3: SDIO reset + CMD0 + CMD5 + CMD3 + CMD7
  RegWriteDword (Ctx, L"Step", 3u);
  (void)DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_ABORT, &AbortVal, NULL);
  SleepMs (2);

  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_GO_IDLE_STATE, 0u, FALSE, FALSE, TRUE, NULL);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: CMD0 failed 0x%08lx rint=0x%08lx", Status, Ctx->Sdio.LastRintSts);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  SleepMs (2);

  Status = DwSdioSendCmd (&Ctx->Sdio, SDIO_CMD_SEND_OP_COND, 0u, TRUE, FALSE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: CMD5 probe failed 0x%08lx rint=0x%08lx", Status, Ctx->Sdio.LastRintSts);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }

  Ocr = Resp & SDIO_R4_OCR_MASK;
  if (Ocr == 0u) {
    Ocr = SDIO_OCR_3V2_3V4;
  }
  OsLog ("bcmwifi: CMD5 OCR=0x%08lx funcs=%lu", Resp, SDIO_R4_FUNC_COUNT (Resp));

  for (Tries = 0; Tries < 100u; Tries++) {
    Status = DwSdioSendCmd (&Ctx->Sdio, SDIO_CMD_SEND_OP_COND, Ocr & SDIO_OCR_3V2_3V4, TRUE, FALSE, FALSE, &Resp);
    if (NT_SUCCESS (Status) && ((Resp & SDIO_R4_READY) != 0)) {
      break;
    }
    SleepMs (10);
  }
  if (!NT_SUCCESS (Status) || ((Resp & SDIO_R4_READY) == 0)) {
    OsLog ("bcmwifi: CMD5 ready timeout st=0x%08lx resp=0x%08lx", Status, Resp);
    RegWriteDword (Ctx, L"LastStatus", STATUS_IO_TIMEOUT);
    return STATUS_IO_TIMEOUT;
  }

  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_SEND_RELATIVE_ADDR, 0u, TRUE, TRUE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: CMD3 failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  Rca = (USHORT)((Resp >> 16) & 0xFFFFu);
  RegWriteDword (Ctx, L"Rca", Rca);

  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_SELECT_CARD, (ULONG)Rca << 16, TRUE, TRUE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: CMD7(0x%04x) failed 0x%08lx", Rca, Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  OsLog ("bcmwifi: CMD3 RCA=0x%04x CMD7 OK", Rca);

  // Step 4: CCCR & CIS MANFID
  RegWriteDword (Ctx, L"Step", 4u);
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_CCCR_REV, &CccrRev, NULL);
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_SD_REV, &SdRev, NULL);
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_CAPS, &Caps, NULL);
  Status = ReadCisManfid (&Ctx->Sdio, &Vid, &Pid);
  RegWriteDword (Ctx, L"CisVid", Vid);
  RegWriteDword (Ctx, L"CisPid", Pid);
  OsLog ("bcmwifi: CCCR rev=0x%02x sd=0x%02x caps=0x%02x CIS VID=0x%04x PID=0x%04x (st=0x%08lx)",
         CccrRev, SdRev, Caps, Vid, Pid, Status);

  // Step 5: Enable Function 1 & wake ALP clock
  RegWriteDword (Ctx, L"Step", 5u);
  IoEx = SDIO_FUNC1_MASK;
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_IOEx, &IoEx, NULL);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: enable F1 failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  for (Tries = 0; Tries < 50u; Tries++) {
    Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_IORx, &IoRx, NULL);
    if (NT_SUCCESS (Status) && ((IoRx & SDIO_FUNC1_MASK) != 0)) {
      break;
    }
    SleepMs (5);
  }
  if ((IoRx & SDIO_FUNC1_MASK) == 0) {
    OsLog ("bcmwifi: F1 IORx timeout (0x%02x)", IoRx);
    RegWriteDword (Ctx, L"LastStatus", STATUS_IO_TIMEOUT);
    return STATUS_IO_TIMEOUT;
  }

  Csr = SBSDIO_FORCE_ALP | SBSDIO_FORCE_HW_CLKREQ_OFF;
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: ALP request failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  for (Tries = 0; Tries < 50u; Tries++) {
    Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
    if (NT_SUCCESS (Status) && ((Csr & SBSDIO_ALP_AVAIL) != 0)) {
      break;
    }
    SleepMs (2);
  }
  if ((Csr & SBSDIO_ALP_AVAIL) == 0) {
    OsLog ("bcmwifi: ALP timeout (CSR=0x%02x)", Csr);
    RegWriteDword (Ctx, L"LastStatus", STATUS_IO_TIMEOUT);
    return STATUS_IO_TIMEOUT;
  }
  OsLog ("bcmwifi: F1 enabled, ALP ready (CSR=0x%02x)", Csr);

  // Step 6: Map SiliconBackplane 0x18000000 and read ChipID via CMD52 + CMD53
  RegWriteDword (Ctx, L"Step", 6u);
  Status = SetBackplaneWindow (&Ctx->Sdio, SI_ENUM_BASE);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: SetBackplaneWindow failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }

  Status = ReadBackplane32ViaCmd52 (&Ctx->Sdio, SI_ENUM_BASE, &ChipIdReg);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: ChipID CMD52 read failed 0x%08lx", Status);
    RegWriteDword (Ctx, L"LastStatus", (ULONG)Status);
    return Status;
  }
  ChipId  = (USHORT)(ChipIdReg & 0xFFFFu);
  ChipRev = (UCHAR)((ChipIdReg >> 16) & 0xFu);

  RegWriteDword (Ctx, L"ChipIdReg", ChipIdReg);
  RegWriteDword (Ctx, L"ChipId", ChipId);

  Status = DwSdioCmd53Read4 (&Ctx->Sdio, 1u, SBSDIO_SB_ACCESS_2_4B_FLAG, &ChipId53);
  RegWriteDword (Ctx, L"Cmd53ChipIdReg", ChipId53);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: J1 PARTIAL ChipID=0x%04x rev=%u cc=0x%08lx (CMD53 err=0x%08lx rint=0x%08lx id=0x%08lx)",
           ChipId, ChipRev, ChipIdReg, Status, Ctx->Sdio.LastRintSts, Ctx->Sdio.LastIdSts);
  } else {
    OsLog ("bcmwifi: J1 PASS ChipID=0x%04x rev=%u cc=0x%08lx (CMD53=0x%08lx)",
           ChipId, ChipRev, ChipIdReg, ChipId53);
  }

  RegWriteDword (Ctx, L"LastStatus", (ULONG)STATUS_SUCCESS);
  return STATUS_SUCCESS;
}

//
// ---------------------------------------------------------------------------
// KMDF lifecycle
// ---------------------------------------------------------------------------
//
VOID
BcmProbeWorker (
  IN WDFWORKITEM  WorkItem
  )
{
  PBCM_DEVICE_CONTEXT  Ctx = GetBcmCtx (WdfWorkItemGetParentObject (WorkItem));
  LARGE_INTEGER        Delay;
  // Revue Claude 13/12 : en SMP (4 coeurs depuis v6I), rmi4hid (D0Entry) et ce
  // pilote partagent HSI2C3 -> PMIC S2MPS11 sans verrou commun. On laisse le
  // tactile finir son init avant toute transaction PMIC.
  Delay.QuadPart = -20LL * 1000 * 1000 * 10;   // 20 s
  OsLog ("bcmwifi: J1 differe de 20 s (HSI2C3 partage avec rmi4hid)");
  KeDelayExecutionThread (KernelMode, FALSE, &Delay);
  (void)RunMilestoneJ1 (Ctx);
}

NTSTATUS
BcmEvtD0Entry (
  IN WDFDEVICE               Device,
  IN WDF_POWER_DEVICE_STATE  PreviousState
  )
{
  PBCM_DEVICE_CONTEXT  Ctx = GetBcmCtx (Device);

  UNREFERENCED_PARAMETER (PreviousState);
  WdfWorkItemEnqueue (Ctx->ProbeWork);
  return STATUS_SUCCESS;
}

NTSTATUS
BcmEvtD0Exit (
  IN WDFDEVICE               Device,
  IN WDF_POWER_DEVICE_STATE  TargetState
  )
{
  PBCM_DEVICE_CONTEXT  Ctx = GetBcmCtx (Device);

  UNREFERENCED_PARAMETER (TargetState);
  WdfWorkItemFlush (Ctx->ProbeWork);

  if (Ctx->SdioInited) {
    DwSdioCleanup (&Ctx->Sdio);
    Ctx->SdioInited = FALSE;
  }
  if ((Ctx->GpioTBase != NULL) && (Ctx->GpioRtBase != NULL)) {
    SdioPinsConfig (Ctx, FALSE);
    WlanPowerSet (Ctx, FALSE);
  }
  return STATUS_SUCCESS;
}

static PUCHAR
MapFixedIo (
  IN ULONG  PhysAddr,
  IN ULONG  Size
  )
{
  PHYSICAL_ADDRESS  Pa;

  Pa.QuadPart = PhysAddr;
  return (PUCHAR)MmMapIoSpace (Pa, Size, MmNonCached);
}

NTSTATUS
BcmEvtPrepareHardware (
  IN WDFDEVICE     Device,
  IN WDFCMRESLIST  ResourcesRaw,
  IN WDFCMRESLIST  ResourcesTranslated
  )
{
  PBCM_DEVICE_CONTEXT               Ctx = GetBcmCtx (Device);
  ULONG                             Count;
  ULONG                             Idx;
  PHYSICAL_ADDRESS                  DwmciPhys;

  UNREFERENCED_PARAMETER (ResourcesRaw);

  DwmciPhys.QuadPart = DWMCI1_DEFAULT_PHYS;
  Ctx->DwmciSize     = DWMCI1_DEFAULT_SIZE;

  Count = WdfCmResourceListGetCount (ResourcesTranslated);
  for (Idx = 0; Idx < Count; Idx++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR  Desc = WdfCmResourceListGetDescriptor (ResourcesTranslated, Idx);
    if (Desc->Type == CmResourceTypeMemory) {
      DwmciPhys      = Desc->u.Memory.Start;
      Ctx->DwmciSize = Desc->u.Memory.Length;
      break;
    }
  }

  Ctx->DwmciBase  = (PUCHAR)MmMapIoSpace (DwmciPhys, Ctx->DwmciSize, MmNonCached);
  Ctx->CmuBase    = MapFixedIo (CMU_FSYS_PHYS, CMU_FSYS_SIZE);
  Ctx->GpioRtBase = MapFixedIo (GPIO_RT_PHYS, GPIO_RT_SIZE);
  Ctx->GpioTBase  = MapFixedIo (GPIO_T_PHYS, GPIO_T_SIZE);
  Ctx->GpioBBase  = MapFixedIo (GPIO_B_PHYS, GPIO_B_SIZE);
  Ctx->HsI2c3Base = MapFixedIo (HSI2C3_PHYS, HSI2C3_SIZE);

  if ((Ctx->DwmciBase == NULL) || (Ctx->CmuBase == NULL) || (Ctx->GpioRtBase == NULL) ||
      (Ctx->GpioTBase == NULL) || (Ctx->GpioBBase == NULL) || (Ctx->HsI2c3Base == NULL)) {
    OsLog ("bcmwifi: MmMapIoSpace failed (res=%lu)", Count);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  (void)WdfDeviceOpenRegistryKey (Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                  WDF_NO_OBJECT_ATTRIBUTES, &Ctx->RegKey);
  OsLog ("bcmwifi: PrepareHardware OK (dw_mmc1=0x%08lx len=0x%lx res=%lu)",
         DwmciPhys.LowPart, Ctx->DwmciSize, Count);
  return STATUS_SUCCESS;
}

NTSTATUS
BcmEvtReleaseHardware (
  IN WDFDEVICE     Device,
  IN WDFCMRESLIST  ResourcesTranslated
  )
{
  PBCM_DEVICE_CONTEXT  Ctx = GetBcmCtx (Device);

  UNREFERENCED_PARAMETER (ResourcesTranslated);

  if (Ctx->RegKey != NULL) {
    WdfRegistryClose (Ctx->RegKey);
    Ctx->RegKey = NULL;
  }
  if (Ctx->DwmciBase != NULL)  { MmUnmapIoSpace (Ctx->DwmciBase, Ctx->DwmciSize); Ctx->DwmciBase = NULL; }
  if (Ctx->CmuBase != NULL)    { MmUnmapIoSpace (Ctx->CmuBase, CMU_FSYS_SIZE);   Ctx->CmuBase = NULL; }
  if (Ctx->GpioRtBase != NULL) { MmUnmapIoSpace (Ctx->GpioRtBase, GPIO_RT_SIZE); Ctx->GpioRtBase = NULL; }
  if (Ctx->GpioTBase != NULL)  { MmUnmapIoSpace (Ctx->GpioTBase, GPIO_T_SIZE);   Ctx->GpioTBase = NULL; }
  if (Ctx->GpioBBase != NULL)  { MmUnmapIoSpace (Ctx->GpioBBase, GPIO_B_SIZE);   Ctx->GpioBBase = NULL; }
  if (Ctx->HsI2c3Base != NULL) { MmUnmapIoSpace (Ctx->HsI2c3Base, HSI2C3_SIZE);  Ctx->HsI2c3Base = NULL; }
  return STATUS_SUCCESS;
}

NTSTATUS
BcmEvtDeviceAdd (
  IN     WDFDRIVER        Driver,
  IN OUT PWDFDEVICE_INIT  DeviceInit
  )
{
  NTSTATUS                      Status;
  WDF_PNPPOWER_EVENT_CALLBACKS  Pnp;
  WDF_OBJECT_ATTRIBUTES         Attrs;
  WDF_WORKITEM_CONFIG           WorkCfg;
  WDFDEVICE                     Device;
  PBCM_DEVICE_CONTEXT           Ctx;

  UNREFERENCED_PARAMETER (Driver);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = BcmEvtPrepareHardware;
  Pnp.EvtDeviceReleaseHardware = BcmEvtReleaseHardware;
  Pnp.EvtDeviceD0Entry         = BcmEvtD0Entry;
  Pnp.EvtDeviceD0Exit          = BcmEvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (DeviceInit, &Pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attrs, BCM_DEVICE_CONTEXT);
  Status = WdfDeviceCreate (&DeviceInit, &Attrs, &Device);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Ctx = GetBcmCtx (Device);
  RtlZeroMemory (Ctx, sizeof (*Ctx));
  Ctx->Device = Device;

  WDF_WORKITEM_CONFIG_INIT (&WorkCfg, BcmProbeWorker);
  WDF_OBJECT_ATTRIBUTES_INIT (&Attrs);
  Attrs.ParentObject = Device;
  return WdfWorkItemCreate (&WorkCfg, &Attrs, &Ctx->ProbeWork);
}

NTSTATUS
DriverEntry (
  IN PDRIVER_OBJECT   DriverObject,
  IN PUNICODE_STRING  RegistryPath
  )
{
  WDF_DRIVER_CONFIG  Config;

  OsLogInit ();
  OsLog ("bcmwifi: DriverEntry (J1 probe)");

  WDF_DRIVER_CONFIG_INIT (&Config, BcmEvtDeviceAdd);
  return WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
