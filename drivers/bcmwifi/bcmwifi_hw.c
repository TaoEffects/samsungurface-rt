/** @file
  bcmwifi_hw — Couche materielle BCM4354 (SDIO dw_mmc1 + FW/NVRAM + SDPCM/BCDC
  + supplicant WPA2-PSK hote + TX/RX 802.3), compilee avec <ntddk.h>.

  Reprend integralement les sequences validees J1c + J2c + J3 :
    - PMIC S2MPS11 (HSI2C3 0x66, RTC_CTRL=0x0B) apres garde SMP 20 s post-boot ;
    - SMU dw_mmc1 (0x12211200) bypass ; IDMAC 4 bits 25 MHz SDR ;
    - EROM DMP avec CR4 MWRAP (0x18102000), RstVec@0, FW+NVRAM, FWCON ;
    - Canal SDPCM 0/1 (IOCTL BCDC / evenements LINK & ASSOC_REQ_IE) et canal 2 (802.3 + EAPOL).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <ntddk.h>
#include <ntstrsafe.h>

#define OSLOG_GLOBAL
#include "oslog.h"
#include "bcm4354_j1.h"
#include "bcm4354_j3.h"
#include "dwmmc_sdio.h"
#include "bcmwifi_wpa2.h"
#include "bcmwifi_hw.h"

#define BCMWIFI_ENABLE_PMIC_32K   1

#define DWMCI1_DEFAULT_PHYS       0x12210000u
#define DWMCI1_DEFAULT_SIZE       0x1000u
#define DWMCI1_SMU_PHYS           0x12211000u
#define DWMCI1_SMU_SIZE           0x1000u
#define DWMCI1_MPSBEGIN0_OFF      0x200u
#define DWMCI1_MPSEND0_OFF        0x204u
#define DWMCI1_MPSCTRL0_OFF       0x20Cu
#define DWMCI_MPSCTRL_BYPASS      0x000000F1u
#define DWMCI_SDR_TIMING          0x03040000u
#define CLKSEL_CIU_DIV(x)         ((((x) >> 24) & 0x7u) + 1u)

#define BCMWIFI_FW_PATH           L"\\SystemRoot\\System32\\drivers\\bcmwifi\\brcmfmac4354-sdio.bin"
#define BCMWIFI_NVRAM_PATH        L"\\SystemRoot\\System32\\drivers\\bcmwifi\\nvram_net.txt"
#define BCMWIFI_POOL_TAG          'WMcB'
#define BCMWIFI_MAX_BLOB_BYTES    (2u * 1024u * 1024u)
#define BCMWIFI_DMA_CHUNK_BYTES   4096u

#define HW_TX_BUF_BYTES           2048u
#define HW_RX_BUF_BYTES           4096u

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
#define S2MPS11_REG_RTC_CTRL      0x0Bu
#define S2MPS11_CLK_BT_BIT        (1u << 2)
#define S2MPS11_REG_LDO2_CTRL     0x3Eu

typedef struct _BCMA_CORE_ADDRS {
  ULONG  Cr4Base;
  ULONG  Cr4Wrap;
  ULONG  Cr4MWrap;
  ULONG  Cr4SWrap;
  ULONG  SdioBase;
  ULONG  SdioWrap;
  ULONG  D11Base;
  ULONG  D11Wrap;
} BCMA_CORE_ADDRS;

typedef struct _BCM_HW_CTX {
  PVOID             MiniportCtx;
  BCM_HW_CALLBACKS  Callbacks;

  PUCHAR            DwmciBase;
  ULONG             DwmciSize;
  PUCHAR            DwmciSmuBase;
  BOOLEAN           DwmciSmuMapped;
  PUCHAR            CmuBase;
  PUCHAR            GpioRtBase;
  PUCHAR            GpioTBase;
  PUCHAR            GpioBBase;
  PUCHAR            HsI2c3Base;

  DW_SDIO_HOST      Sdio;
  BOOLEAN           SdioInited;
  ULONG             CurSbWindow;
  ULONG             SdioCoreBase;

  UCHAR             TxSeq;
  UCHAR             TxMax;
  USHORT            DcmdReqId;
  UCHAR             MacAddr[6];
  UCHAR             Bssid[6];

  PUCHAR            TxBuf;
  PUCHAR            RxBuf;

  CHAR              TargetSsid[33];
  ULONG             TargetSsidLen;
  BOOLEAN           UsePsk;
  BOOLEAN           AllowTkipGroup;
  BOOLEAN           RawLinkUp;
  BOOLEAN           SupKeyed;
  BOOLEAN           IndicatedUp;
  BOOLEAN           NeedTkipRetry;
  ULONGLONG         RawLinkUpTimeMs;
  ULONG             LinkSpeedBps;
  ULONG             EventLogCount;
  ULONG             RxDataLogCount;
  ULONG             TxDataLogCount;

  BOOLEAN           HasOverrideMac;
  UCHAR             OverrideMac[6];

  BCM_WPA2_CTX      Wpa2;
  UCHAR             IovarBuf[640];
  BOOLEAN           AssocReqIeCaptured;
  BOOLEAN           PendingAssocIeQuery;
  BOOLEAN           PendingIndicateUp;
  BOOLEAN           PendingIndicateDown;

  UCHAR             EapolQ[4][512];
  ULONG             EapolQLen[4];
  ULONG             EapolQHead;
  ULONG             EapolQTail;
  ULONG             EapolQCount;

  BOOLEAN              NativeMode;
  BOOLEAN              NativeConnecting;
  BOOLEAN              NativeAssociated;
  UCHAR                NativeLastBssid[6];
  BCM_HW_NATIVE_EVENT  NativeEvQ[8];
  ULONG                NativeEvHead;
  ULONG                NativeEvTail;
  ULONG                NativeEvCount;
  UCHAR                CachedReqIes[BCM_ASSOC_MAX_IES];
  ULONG                CachedReqIeLen;
  UCHAR                CachedRespIes[BCM_ASSOC_MAX_IES];
  ULONG                CachedRespIeLen;

  KSPIN_LOCK        BssLock;
  BCM_BSS_ENTRY     *BssCache;
  ULONG             BssCount;
  USHORT            ScanSyncId;
  BOOLEAN           ScanInProgress;
  BOOLEAN           ScanCompletedPending;
  ULONGLONG         ScanStartMs;
  NTSTATUS          ScanPendingStatus;
} BCM_HW_CTX;

//
// ---------------------------------------------------------------------------
// Helpers registre & log partages
// ---------------------------------------------------------------------------
//

VOID
BcmOsLogInit (
  VOID
  )
{
  OsLogInit ();
}

VOID
BcmOsLogPrint (
  const CHAR  *Fmt,
  ...
  )
{
  CHAR               Buf[220];
  __builtin_va_list  Args;
  size_t             Len = 0;

  if (mOsLog == NULL) {
    return;
  }
  OSLOG_VA_START (Args, Fmt);
  if (NT_SUCCESS (RtlStringCbVPrintfA (Buf, sizeof (Buf), Fmt, Args))) {
    if (NT_SUCCESS (RtlStringCbLengthA (Buf, sizeof (Buf), &Len)) && (Len > 0u)) {
      OsLogWrite (Buf, Len);
    }
  }
  OSLOG_VA_END (Args);
}

static __inline ULONG
RegRd (PUCHAR Page, ULONG Offset)
{
  return READ_REGISTER_ULONG ((volatile ULONG *)(Page + Offset));
}

static __inline VOID
RegWr (PUCHAR Page, ULONG Offset, ULONG Value)
{
  WRITE_REGISTER_ULONG ((volatile ULONG *)(Page + Offset), Value);
}

static __inline VOID
RegOr (PUCHAR Page, ULONG Offset, ULONG Value)
{
  RegWr (Page, Offset, RegRd (Page, Offset) | Value);
}

static VOID
SleepMs (ULONG Ms)
{
  LARGE_INTEGER Interval;
  Interval.QuadPart = -(LONGLONG)Ms * 10000ll;
  KeDelayExecutionThread (KernelMode, FALSE, &Interval);
}

static __inline USHORT
Be16 (USHORT Val)
{
  return (USHORT)((Val >> 8) | (Val << 8));
}

static __inline ULONG
Be32 (ULONG Val)
{
  return ((Val >> 24) & 0xFFu) |
         ((Val >> 8) & 0xFF00u) |
         ((Val & 0xFF00u) << 8) |
         ((Val & 0xFFu) << 24);
}

static VOID
GpioSetCon (PUCHAR Page, ULONG Offset, ULONG Pin, ULONG Func)
{
  ULONG Val = RegRd (Page, Offset);
  Val &= ~(0xFu << (Pin * 4u));
  Val |= (Func & 0xFu) << (Pin * 4u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetPud (PUCHAR Page, ULONG Offset, ULONG Pin, ULONG Pull)
{
  ULONG Val = RegRd (Page, Offset);
  Val &= ~(0x3u << (Pin * 2u));
  Val |= (Pull & 0x3u) << (Pin * 2u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetDrv (PUCHAR Page, ULONG Offset, ULONG Pin, ULONG Level)
{
  ULONG Val = RegRd (Page, Offset);
  Val &= ~(0x3u << (Pin * 2u));
  Val |= (Level & 0x3u) << (Pin * 2u);
  RegWr (Page, Offset, Val);
}

static VOID
GpioSetDat (PUCHAR Page, ULONG Offset, ULONG Pin, BOOLEAN High)
{
  ULONG Val = RegRd (Page, Offset);
  if (High) {
    Val |= (1u << Pin);
  } else {
    Val &= ~(1u << Pin);
  }
  RegWr (Page, Offset, Val);
}

//
// ---------------------------------------------------------------------------
// HSI2C3 -> S2MPS11 PMIC
// ---------------------------------------------------------------------------
//

static VOID
HsI2c3Init (PBCM_HW_CTX Ctx)
{
  ULONG  Filter, Temp0, Temp1, Temp2 = 0, Div, SclL, Val;
  PUCHAR H = Ctx->HsI2c3Base;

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
HsI2c3Xfer (PBCM_HW_CTX Ctx, UCHAR Addr, BOOLEAN IsRead, BOOLEAN Stop, PUCHAR Buf, ULONG Len)
{
  PUCHAR H = Ctx->HsI2c3Base;
  ULONG  Ctl, Auto, Fifo, Trans, Idx = 0, Waited = 0;

  RegWr (H, HSI2C_TIMEOUT, RegRd (H, HSI2C_TIMEOUT) & ~(1u << 31));
  RegWr (H, HSI2C_FIFO_CTL, (1u << 0) | (1u << 1) | (0x20u << 16) | (0x20u << 4));

  Ctl = RegRd (H, HSI2C_CTL) & ~((1u << 6) | (1u << 7));
  Ctl |= IsRead ? (1u << 6) : (1u << 7);

  Auto = RegRd (H, HSI2C_AUTO_CONFIG) & ~((1u << 16) | (1u << 17) | 0xFFFFu);
  if (IsRead) { Auto |= (1u << 16); }
  if (Stop)   { Auto |= (1u << 17); }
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
S2mps11ReadReg (PBCM_HW_CTX Ctx, UCHAR Reg, PUCHAR Val)
{
  NTSTATUS Status;
  UCHAR    Tx = Reg;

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
S2mps11WriteReg (PBCM_HW_CTX Ctx, UCHAR Reg, UCHAR Val)
{
  NTSTATUS Status;
  UCHAR    Tx[2];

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
ConfigurePmic32k (PBCM_HW_CTX Ctx)
{
  NTSTATUS Status;
  UCHAR    PmicId = 0, RtcPre = 0, RtcPost = 0, Ldo2 = 0;

  HsI2c3Init (Ctx);
  Status = S2mps11ReadReg (Ctx, S2MPS11_REG_ID, &PmicId);
  if (!NT_SUCCESS (Status) || (PmicId == 0u) || (PmicId == 0xFFu)) {
    OsLog ("bcmwifi: PMIC probe failed (id=0x%02x st=0x%08lx)", PmicId, Status);
    return;
  }

  S2mps11ReadReg (Ctx, S2MPS11_REG_RTC_CTRL, &RtcPre);
  S2mps11ReadReg (Ctx, S2MPS11_REG_LDO2_CTRL, &Ldo2);
  RtcPost = RtcPre;

#if BCMWIFI_ENABLE_PMIC_32K
  if ((RtcPre & S2MPS11_CLK_BT_BIT) == 0) {
    UCHAR Target = (UCHAR)(RtcPre | S2MPS11_CLK_BT_BIT);
    Status = S2mps11WriteReg (Ctx, S2MPS11_REG_RTC_CTRL, Target);
    SleepMs (2);
    if (NT_SUCCESS (Status)) {
      S2mps11ReadReg (Ctx, S2MPS11_REG_RTC_CTRL, &RtcPost);
    }
  }
#endif

  OsLog ("bcmwifi: PMIC ID=0x%02x RTC_CTRL=0x%02x->0x%02x LDO2=0x%02x",
         PmicId, RtcPre, RtcPost, Ldo2);
}

//
// ---------------------------------------------------------------------------
// Pins / CMU clocks / dw_mmc1 / SMU
// ---------------------------------------------------------------------------
//

static VOID
SdioPinsConfig (PBCM_HW_CTX Ctx, BOOLEAN EnableSdio)
{
  static const ULONG Pins[] = { 0, 1, 3, 4, 5, 6 };

  for (ULONG Idx = 0; Idx < RTL_NUMBER_OF (Pins); Idx++) {
    ULONG Pin = Pins[Idx];
    GpioSetCon (Ctx->GpioTBase, GPC1_CON, Pin, EnableSdio ? GPIO_FUNC_SDIO : GPIO_FUNC_INPUT);
    if (EnableSdio) {
      GpioSetPud (Ctx->GpioTBase, GPC1_PUD, Pin, (Pin == 0u) ? GPIO_PULL_NONE : GPIO_PULL_UP);
      GpioSetDrv (Ctx->GpioTBase, GPC1_DRV, Pin, (Pin == 0u) ? DRV_LV4 : DRV_LV3);
    } else {
      GpioSetPud (Ctx->GpioTBase, GPC1_PUD, Pin, GPIO_PULL_NONE);
    }
  }
}

static VOID
WlanPowerSet (PBCM_HW_CTX Ctx, BOOLEAN On)
{
  GpioSetCon (Ctx->GpioRtBase, GPY7_CON, WLAN_EN_PIN, GPIO_FUNC_OUTPUT);
  GpioSetPud (Ctx->GpioRtBase, GPY7_PUD, WLAN_EN_PIN, GPIO_PULL_NONE);
  GpioSetDat (Ctx->GpioRtBase, GPY7_DAT, WLAN_EN_PIN, On);
}

static VOID
WlanBoardReset (PBCM_HW_CTX Ctx)
{
  SdioPinsConfig (Ctx, FALSE);
  WlanPowerSet (Ctx, FALSE);
  SleepMs (50);
  SdioPinsConfig (Ctx, TRUE);
  WlanPowerSet (Ctx, TRUE);
  SleepMs (150);
}

static ULONG
CmuPllRate (PBCM_HW_CTX Ctx, ULONG ConOffset)
{
  ULONG Reg = RegRd (Ctx->CmuBase, ConOffset);
  ULONG Mdiv, Pdiv, Sdiv;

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
CmuMuxSourceRate (PBCM_HW_CTX Ctx, ULONG Source)
{
  static const ULONG PllOffsets[] = {
    0u, CLK_CPLL_CON0, CLK_DPLL_CON0, CLK_MPLL_CON0,
    CLK_SPLL_CON0, CLK_IPLL_CON0, CLK_EPLL_CON0, CLK_RPLL_CON0
  };
  if (Source == 0u) {
    return XXTI_HZ;
  }
  return (Source < RTL_NUMBER_OF (PllOffsets)) ? CmuPllRate (Ctx, PllOffsets[Source]) : 0u;
}

static ULONG
Mmc1ClockInit (PBCM_HW_CTX Ctx)
{
  ULONG Reg, Retry, Source, Div, Rate;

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

static VOID
ConfigureDwmci1Smu (PBCM_HW_CTX Ctx)
{
  ULONG VerId = 0, Hcon = 0, BeginPre = 0, EndPre = 0, CtrlPre = 0, CtrlPost = 0;

  DwSdioGetHwInfo (&Ctx->Sdio, &VerId, &Hcon);
  OsLog ("bcmwifi: dw_mmc1 VERID=0x%08lx HCON=0x%08lx", VerId, Hcon);

  if (Ctx->DwmciSmuBase == NULL) {
    return;
  }

  BeginPre = RegRd (Ctx->DwmciSmuBase, DWMCI1_MPSBEGIN0_OFF);
  EndPre   = RegRd (Ctx->DwmciSmuBase, DWMCI1_MPSEND0_OFF);
  CtrlPre  = RegRd (Ctx->DwmciSmuBase, DWMCI1_MPSCTRL0_OFF);

  RegWr (Ctx->DwmciSmuBase, DWMCI1_MPSBEGIN0_OFF, 0u);
  RegWr (Ctx->DwmciSmuBase, DWMCI1_MPSEND0_OFF, 0xFFFFFFFFu);
  RegWr (Ctx->DwmciSmuBase, DWMCI1_MPSCTRL0_OFF, DWMCI_MPSCTRL_BYPASS);
  __asm__ volatile ("dsb" ::: "memory");

  CtrlPost = RegRd (Ctx->DwmciSmuBase, DWMCI1_MPSCTRL0_OFF);
  OsLog ("bcmwifi: SMU pre begin=0x%lx end=0x%lx ctrl=0x%lx -> 0x%lx",
         BeginPre, EndPre, CtrlPre, CtrlPost);
}

//
// ---------------------------------------------------------------------------
// Backplane & EROM / FW / NVRAM
// ---------------------------------------------------------------------------
//

static ULONG
ReadSdioSbWindow (PBCM_HW_CTX Ctx)
{
  UCHAR Low = 0, Mid = 0, High = 0;
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 1u, SBSDIO_FUNC1_SBADDRLOW, &Low, NULL);
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 1u, SBSDIO_FUNC1_SBADDRMID, &Mid, NULL);
  (void)DwSdioCmd52 (&Ctx->Sdio, FALSE, 1u, SBSDIO_FUNC1_SBADDRHIGH, &High, NULL);
  return ((ULONG)High << 24) | ((ULONG)Mid << 16) | ((ULONG)Low << 8);
}

static VOID
LogSdioError (PBCM_HW_CTX Ctx, const CHAR *Tag, BOOLEAN Write, ULONG Addr, NTSTATUS Status)
{
  ULONG SbWin = ReadSdioSbWindow (Ctx);
  OsLog ("bcmwifi: %s FAIL %s@0x%08lx st=0x%08lx rint=0x%08lx id=0x%08lx des0=0x%08lx sts=0x%08lx win=0x%08lx",
         Tag, Write ? "WR" : "RD", Addr, Status,
         Ctx->Sdio.LastRintSts, Ctx->Sdio.LastIdSts, Ctx->Sdio.LastDes0, Ctx->Sdio.LastStatus, SbWin);
}

static NTSTATUS
SetBackplaneWindow (PBCM_HW_CTX Ctx, ULONG BaseAddr)
{
  NTSTATUS Status;
  ULONG    Window = BaseAddr & SBSDIO_SB_WINDOW_MASK;
  UCHAR    Low  = (UCHAR)((Window >> 8) & 0x80u);
  UCHAR    Mid  = (UCHAR)((Window >> 16) & 0xFFu);
  UCHAR    High = (UCHAR)((Window >> 24) & 0xFFu);

  if (Window == Ctx->CurSbWindow) {
    return STATUS_SUCCESS;
  }
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_SBADDRLOW, &Low, NULL);
  if (!NT_SUCCESS (Status)) { Ctx->CurSbWindow = 0xFFFFFFFFu; return Status; }
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_SBADDRMID, &Mid, NULL);
  if (!NT_SUCCESS (Status)) { Ctx->CurSbWindow = 0xFFFFFFFFu; return Status; }
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_SBADDRHIGH, &High, NULL);
  if (!NT_SUCCESS (Status)) { Ctx->CurSbWindow = 0xFFFFFFFFu; return Status; }
  Ctx->CurSbWindow = Window;
  return STATUS_SUCCESS;
}

static NTSTATUS
BackplaneRead32 (PBCM_HW_CTX Ctx, ULONG PhysAddr, PULONG Value)
{
  NTSTATUS Status = SetBackplaneWindow (Ctx, PhysAddr);
  if (!NT_SUCCESS (Status)) { return Status; }
  return DwSdioCmd53DmaRead4 (&Ctx->Sdio, 1u,
                              (PhysAddr & SBSDIO_SB_OFT_ADDR_MASK) | SBSDIO_SB_ACCESS_2_4B_FLAG,
                              Value);
}

static NTSTATUS
BackplaneWrite32 (PBCM_HW_CTX Ctx, ULONG PhysAddr, ULONG Value)
{
  NTSTATUS Status = SetBackplaneWindow (Ctx, PhysAddr);
  if (!NT_SUCCESS (Status)) { return Status; }
  return DwSdioCmd53DmaWrite4 (&Ctx->Sdio, 1u,
                               (PhysAddr & SBSDIO_SB_OFT_ADDR_MASK) | SBSDIO_SB_ACCESS_2_4B_FLAG,
                               Value);
}

static NTSTATUS
BackplaneTransferDma (PBCM_HW_CTX Ctx, BOOLEAN Write, ULONG PhysAddr, PUCHAR Buf, ULONG Len, PULONG FailAddr)
{
  NTSTATUS Status;
  ULONG    Offset = 0;

  while (Offset < Len) {
    ULONG CurAddr  = PhysAddr + Offset;
    ULONG WinRem   = 0x8000u - (CurAddr & SBSDIO_SB_OFT_ADDR_MASK);
    ULONG Rem      = Len - Offset;
    ULONG Chunk    = (Rem < WinRem) ? Rem : WinRem;
    ULONG SdioAddr = (CurAddr & SBSDIO_SB_OFT_ADDR_MASK) | SBSDIO_SB_ACCESS_2_4B_FLAG;

    Status = SetBackplaneWindow (Ctx, CurAddr);
    if (!NT_SUCCESS (Status)) {
      if (FailAddr != NULL) { *FailAddr = CurAddr; }
      return Status;
    }

    if (Chunk >= 64u) {
      ULONG Aligned = (Chunk > BCMWIFI_DMA_CHUNK_BYTES) ? BCMWIFI_DMA_CHUNK_BYTES : (Chunk & ~63u);
      Status = DwSdioCmd53Dma (&Ctx->Sdio, Write, 1u, TRUE, TRUE, SdioAddr, Buf + Offset, Aligned, 64u);
      if (!NT_SUCCESS (Status)) {
        if (FailAddr != NULL) { *FailAddr = CurAddr; }
        return Status;
      }
      Offset += Aligned;
      continue;
    }

    if (Write && ((Chunk & 3u) != 0u)) {
      UCHAR Pad[64];
      ULONG PadLen = (Chunk + 3u) & ~3u;
      RtlZeroMemory (Pad, PadLen);
      RtlCopyMemory (Pad, Buf + Offset, Chunk);
      Status = DwSdioCmd53Dma (&Ctx->Sdio, TRUE, 1u, FALSE, TRUE, SdioAddr, Pad, PadLen, PadLen);
    } else {
      Status = DwSdioCmd53Dma (&Ctx->Sdio, Write, 1u, FALSE, TRUE, SdioAddr, Buf + Offset, Chunk, Chunk);
    }
    if (!NT_SUCCESS (Status)) {
      if (FailAddr != NULL) { *FailAddr = CurAddr; }
      return Status;
    }
    Offset += Chunk;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS
LoadSystemBlob (PCWSTR NtPath, PUCHAR *OutBuf, PULONG OutLen)
{
  NTSTATUS                  Status;
  UNICODE_STRING            PathStr;
  OBJECT_ATTRIBUTES         Oa;
  IO_STATUS_BLOCK           Iosb;
  HANDLE                    File = NULL;
  FILE_STANDARD_INFORMATION StdInfo;
  ULONG                     Size;
  PUCHAR                    Buf = NULL;

  *OutBuf = NULL;
  *OutLen = 0;

  RtlInitUnicodeString (&PathStr, NtPath);
  InitializeObjectAttributes (&Oa, &PathStr, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

  Status = ZwCreateFile (&File, GENERIC_READ | SYNCHRONIZE, &Oa, &Iosb, NULL,
                         FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                         FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  RtlZeroMemory (&StdInfo, sizeof (StdInfo));
  Status = ZwQueryInformationFile (File, &Iosb, &StdInfo, sizeof (StdInfo), FileStandardInformation);
  if (!NT_SUCCESS (Status)) {
    ZwClose (File);
    return Status;
  }

  if ((StdInfo.EndOfFile.QuadPart <= 0) || (StdInfo.EndOfFile.QuadPart > BCMWIFI_MAX_BLOB_BYTES)) {
    ZwClose (File);
    return STATUS_INVALID_IMAGE_FORMAT;
  }

  Size = StdInfo.EndOfFile.LowPart;
  Buf  = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, Size, BCMWIFI_POOL_TAG);
  if (Buf == NULL) {
    ZwClose (File);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  Status = ZwReadFile (File, NULL, NULL, NULL, &Iosb, Buf, Size, NULL, NULL);
  ZwClose (File);
  if (!NT_SUCCESS (Status) || (Iosb.Information != Size)) {
    ExFreePoolWithTag (Buf, BCMWIFI_POOL_TAG);
    return NT_SUCCESS (Status) ? STATUS_END_OF_FILE : Status;
  }

  *OutBuf = Buf;
  *OutLen = Size;
  return STATUS_SUCCESS;
}

static NTSTATUS
BuildNvramImage (const UCHAR *RawBuf, ULONG RawLen, PUCHAR *OutImg, PULONG OutLen, PULONG OutToken)
{
  ULONG   Idx, OutPos = 0, Padded, Words, Token;
  PUCHAR  Img;
  BOOLEAN InComment = FALSE, LineHasData = FALSE;

  *OutImg   = NULL;
  *OutLen   = 0;
  *OutToken = 0;

  Img = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, RawLen + 16u, BCMWIFI_POOL_TAG);
  if (Img == NULL) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory (Img, RawLen + 16u);

  for (Idx = 0; Idx < RawLen; Idx++) {
    UCHAR Ch = RawBuf[Idx];
    if (Ch == '\r') { continue; }
    if (Ch == '\n') {
      if (LineHasData) { Img[OutPos++] = '\0'; LineHasData = FALSE; }
      InComment = FALSE;
      continue;
    }
    if (InComment) { continue; }
    if (!LineHasData && (Ch == '#')) { InComment = TRUE; continue; }
    if (!LineHasData && ((Ch == ' ') || (Ch == '\t'))) { continue; }
    Img[OutPos++] = Ch;
    LineHasData = TRUE;
  }
  if (LineHasData) {
    Img[OutPos++] = '\0';
  }
  Img[OutPos++] = '\0';

  Padded = (OutPos + 3u) & ~3u;
  while (OutPos < Padded) {
    Img[OutPos++] = '\0';
  }

  Words = Padded / 4u;
  Token = ((~Words) << 16) | (Words & 0xFFFFu);
  Img[OutPos + 0] = (UCHAR)(Token & 0xFFu);
  Img[OutPos + 1] = (UCHAR)((Token >> 8) & 0xFFu);
  Img[OutPos + 2] = (UCHAR)((Token >> 16) & 0xFFu);
  Img[OutPos + 3] = (UCHAR)((Token >> 24) & 0xFFu);
  OutPos += 4u;

  *OutImg   = Img;
  *OutLen   = OutPos;
  *OutToken = Token;
  return STATUS_SUCCESS;
}

static VOID
CommitDmpCore (BCMA_CORE_ADDRS *Addrs, ULONG Part, ULONG Base, BOOLEAN HasMaster, ULONG MWrap, ULONG SWrap)
{
  ULONG Wrap = HasMaster ? ((MWrap != 0u) ? MWrap : SWrap) : ((SWrap != 0u) ? SWrap : MWrap);

  if (Part == BCMA_CORE_ARM_CR4) {
    Addrs->Cr4Base  = Base;
    Addrs->Cr4Wrap  = Wrap;
    Addrs->Cr4MWrap = MWrap;
    Addrs->Cr4SWrap = SWrap;
  } else if (Part == BCMA_CORE_SDIO_DEV) {
    Addrs->SdioBase = Base;
    Addrs->SdioWrap = Wrap;
  } else if ((Part == BCMA_CORE_80211) && (Addrs->D11Base == 0u)) {
    Addrs->D11Base = Base;
    Addrs->D11Wrap = Wrap;
  }
}

static NTSTATUS
ScanDmpErom (PBCM_HW_CTX Ctx, BCMA_CORE_ADDRS *Addrs)
{
  NTSTATUS Status;
  ULONG    EromPtr = 0, Steps;
  ULONG    CurPart = 0, CurBase = 0, CurMWrap = 0, CurSWrap = 0;
  BOOLEAN  CurHasMaster = FALSE;

  RtlZeroMemory (Addrs, sizeof (*Addrs));
  Status = BackplaneRead32 (Ctx, SI_ENUM_BASE + CC_EROMPTR, &EromPtr);
  if (!NT_SUCCESS (Status) || (EromPtr < SI_ENUM_BASE)) {
    return NT_SUCCESS (Status) ? STATUS_DEVICE_DATA_ERROR : Status;
  }

  for (Steps = 0; Steps < 512u; Steps++) {
    ULONG Val = 0, Type;
    Status = BackplaneRead32 (Ctx, EromPtr, &Val);
    if (!NT_SUCCESS (Status)) { return Status; }
    EromPtr += 4u;

    Type = Val & DMP_DESC_MASK;
    if ((Val == 0u) || (Type == DMP_DESC_EOT)) {
      break;
    }
    if (Type == DMP_DESC_COMPONENT) {
      ULONG CompB = 0;
      CommitDmpCore (Addrs, CurPart, CurBase, CurHasMaster, CurMWrap, CurSWrap);
      Status = BackplaneRead32 (Ctx, EromPtr, &CompB);
      if (!NT_SUCCESS (Status)) { return Status; }
      EromPtr += 4u;
      UNREFERENCED_PARAMETER (CompB);
      CurPart      = (Val & DMP_COMP_PARTNUM_MASK) >> DMP_COMP_PARTNUM_SHIFT;
      CurBase      = 0u;
      CurMWrap     = 0u;
      CurSWrap     = 0u;
      CurHasMaster = FALSE;
      continue;
    }
    if (Type == DMP_DESC_MASTER_PORT) {
      CurHasMaster = TRUE;
      continue;
    }
    if ((Val & 0x07u) == DMP_DESC_ADDRESS) {
      ULONG Addr      = Val & DMP_ADDR_BASE_MASK;
      ULONG SlaveType = (Val & DMP_ADDR_SLAVE_MASK) >> DMP_ADDR_SLAVE_SHIFT;
      ULONG SzType    = (Val & DMP_ADDR_SIZE_MASK) >> DMP_ADDR_SIZE_SHIFT;
      ULONG Dummy     = 0;

      if ((Val & 0x08u) != 0u) {
        (void)BackplaneRead32 (Ctx, EromPtr, &Dummy);
        EromPtr += 4u;
      }
      if (SzType == DMP_ADDR_SIZE_DESC) {
        ULONG SzDesc = 0;
        (void)BackplaneRead32 (Ctx, EromPtr, &SzDesc);
        EromPtr += 4u;
        if ((SzDesc & 0x08u) != 0u) {
          (void)BackplaneRead32 (Ctx, EromPtr, &Dummy);
          EromPtr += 4u;
        }
      }
      if ((SlaveType == DMP_SLAVE_TYPE_SLAVE) && (CurBase == 0u))       { CurBase  = Addr; }
      else if ((SlaveType == DMP_SLAVE_TYPE_MWRAP) && (CurMWrap == 0u)) { CurMWrap = Addr; }
      else if ((SlaveType == DMP_SLAVE_TYPE_SWRAP) && (CurSWrap == 0u)) { CurSWrap = Addr; }
    }
  }

  CommitDmpCore (Addrs, CurPart, CurBase, CurHasMaster, CurMWrap, CurSWrap);
  return ((Addrs->Cr4Base != 0u) && (Addrs->Cr4Wrap != 0u) && (Addrs->SdioBase != 0u))
         ? STATUS_SUCCESS
         : STATUS_NOT_FOUND;
}

static NTSTATUS
QueryCr4RamSize (PBCM_HW_CTX Ctx, ULONG Cr4Base, PULONG RamSize)
{
  NTSTATUS Status;
  ULONG    Cap = 0, TotBanks, Idx, Total = 0;

  Status = BackplaneRead32 (Ctx, Cr4Base + ARMCR4_CAP, &Cap);
  if (!NT_SUCCESS (Status)) { return Status; }

  TotBanks = (Cap & ARMCR4_TCBANB_MASK) + ((Cap & ARMCR4_TCBBNB_MASK) >> 4);
  for (Idx = 0; Idx < TotBanks; Idx++) {
    ULONG Info = 0, BankBytes;
    Status = BackplaneWrite32 (Ctx, Cr4Base + ARMCR4_BANKIDX, Idx);
    if (!NT_SUCCESS (Status)) { return Status; }
    Status = BackplaneRead32 (Ctx, Cr4Base + ARMCR4_BANKINFO, &Info);
    if (!NT_SUCCESS (Status)) { return Status; }
    BankBytes = ((Info & ARMCR4_BSZ_MASK) + 1u) * (((Info & ARMCR4_BLK_1K_MASK) != 0u) ? 1024u : 8192u);
    Total += BankBytes;
  }

  *RamSize = (Total != 0u) ? Total : BCM4354_RAM_SIZE_FALLBACK;
  return STATUS_SUCCESS;
}

static NTSTATUS
TestBusSpeedCanary (PBCM_HW_CTX Ctx, ULONG Cr4Base, ULONG FreqHz)
{
  NTSTATUS Status;
  ULONG    IdVal = 0, BankInfo = 0;

  Status = BackplaneRead32 (Ctx, SI_ENUM_BASE, &IdVal);
  if (!NT_SUCCESS (Status) || ((IdVal & 0xFFFFu) != BCM4354_CHIP_ID)) {
    return NT_SUCCESS (Status) ? STATUS_DEVICE_DATA_ERROR : Status;
  }
  Status = BackplaneWrite32 (Ctx, Cr4Base + ARMCR4_BANKIDX, 0u);
  if (!NT_SUCCESS (Status)) { return Status; }
  Status = BackplaneRead32 (Ctx, Cr4Base + ARMCR4_BANKINFO, &BankInfo);
  if (!NT_SUCCESS (Status)) { return Status; }
  OsLog ("bcmwifi: 4-bit %lu Hz canary OK (cc=0x%08lx)", FreqHz, IdVal);
  return STATUS_SUCCESS;
}

static NTSTATUS
ChipDisableCore (PBCM_HW_CTX Ctx, ULONG WrapBase, ULONG PreReset, ULONG ResetVal)
{
  ULONG    Rst = 0, Dummy = 0;
  NTSTATUS Status;

  if (WrapBase == 0u) { return STATUS_SUCCESS; }
  (void)BackplaneRead32 (Ctx, WrapBase + BCMA_RESET_CTL, &Rst);
  if ((Rst & BCMA_RESET_CTL_RESET) == 0u) {
    Status = BackplaneWrite32 (Ctx, WrapBase + BCMA_IOCTL, PreReset | BCMA_IOCTL_FGC | BCMA_IOCTL_CLK);
    if (!NT_SUCCESS (Status)) { return Status; }
    (void)BackplaneRead32 (Ctx, WrapBase + BCMA_IOCTL, &Dummy);
    Status = BackplaneWrite32 (Ctx, WrapBase + BCMA_RESET_CTL, BCMA_RESET_CTL_RESET);
    if (!NT_SUCCESS (Status)) { return Status; }
    KeStallExecutionProcessor (20);
  }
  Status = BackplaneWrite32 (Ctx, WrapBase + BCMA_IOCTL, ResetVal);
  if (!NT_SUCCESS (Status)) { return Status; }
  (void)BackplaneRead32 (Ctx, WrapBase + BCMA_IOCTL, &Dummy);
  return STATUS_SUCCESS;
}

static NTSTATUS
ChipResetCore (PBCM_HW_CTX Ctx, ULONG WrapBase, ULONG PreReset, ULONG ResetVal, ULONG PostReset)
{
  NTSTATUS Status;
  ULONG    Dummy = 0, Rst = 0, Tries;

  Status = ChipDisableCore (Ctx, WrapBase, PreReset, ResetVal | BCMA_IOCTL_FGC | BCMA_IOCTL_CLK);
  if (!NT_SUCCESS (Status)) { return Status; }

  for (Tries = 0; Tries < 50u; Tries++) {
    (void)BackplaneWrite32 (Ctx, WrapBase + BCMA_RESET_CTL, 0u);
    Status = BackplaneRead32 (Ctx, WrapBase + BCMA_RESET_CTL, &Rst);
    if (NT_SUCCESS (Status) && ((Rst & BCMA_RESET_CTL_RESET) == 0u)) {
      break;
    }
    KeStallExecutionProcessor (20);
  }
  if ((Rst & BCMA_RESET_CTL_RESET) != 0u) {
    return STATUS_IO_TIMEOUT;
  }

  Status = BackplaneWrite32 (Ctx, WrapBase + BCMA_IOCTL, PostReset | BCMA_IOCTL_CLK);
  if (!NT_SUCCESS (Status)) { return Status; }
  (void)BackplaneRead32 (Ctx, WrapBase + BCMA_IOCTL, &Dummy);
  KeStallExecutionProcessor (20);
  return STATUS_SUCCESS;
}

static NTSTATUS
SdioSetFbrBlockSize (PDW_SDIO_HOST Host, UCHAR Func, USHORT BlkSize)
{
  NTSTATUS Status;
  UCHAR    Lo = (UCHAR)(BlkSize & 0xFFu);
  UCHAR    Hi = (UCHAR)((BlkSize >> 8) & 0xFFu);
  Status = DwSdioCmd52 (Host, TRUE, 0u, SDIO_FBR_BLKSIZE (Func), &Lo, NULL);
  if (!NT_SUCCESS (Status)) { return Status; }
  return DwSdioCmd52 (Host, TRUE, 0u, SDIO_FBR_BLKSIZE (Func) + 1u, &Hi, NULL);
}

static NTSTATUS
RequestHtClock (PDW_SDIO_HOST Host, PUCHAR FinalCsr)
{
  NTSTATUS Status;
  UCHAR    Csr = SBSDIO_HT_AVAIL_REQ;
  ULONG    Tries;

  Status = DwSdioCmd52 (Host, TRUE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
  if (!NT_SUCCESS (Status)) { return Status; }
  for (Tries = 0; Tries < 200u; Tries++) {
    Status = DwSdioCmd52 (Host, FALSE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
    if (NT_SUCCESS (Status) && ((Csr & SBSDIO_HT_AVAIL) != 0u)) {
      *FinalCsr = Csr;
      return STATUS_SUCCESS;
    }
    SleepMs (5);
  }
  *FinalCsr = Csr;
  return STATUS_IO_TIMEOUT;
}

//
// ---------------------------------------------------------------------------
// Transport F2 SDPCM + BCDC (Control, Events, Data 802.3)
// ---------------------------------------------------------------------------
//

static NTSTATUS
F2TransferDma (PBCM_HW_CTX Ctx, BOOLEAN Write, PUCHAR Buf, ULONG Len)
{
  NTSTATUS Status;
  ULONG    Offset = 0;

  while (Offset < Len) {
    ULONG Rem = Len - Offset;
    if (Rem >= 512u) {
      ULONG Whole = Rem & ~511u;
      if (Whole > 32768u) { Whole = 32768u; }
      Status = DwSdioCmd53Dma (&Ctx->Sdio, Write, 2u, TRUE, FALSE, 0u, Buf + Offset, Whole, 512u);
      if (!NT_SUCCESS (Status)) { return Status; }
      Offset += Whole;
    } else {
      ULONG Aligned4 = (Rem + 3u) & ~3u;
      if (Aligned4 != Rem) {
        UCHAR Pad[512];
        RtlZeroMemory (Pad, Aligned4);
        if (Write) {
          RtlCopyMemory (Pad, Buf + Offset, Rem);
        }
        Status = DwSdioCmd53Dma (&Ctx->Sdio, Write, 2u, FALSE, FALSE, 0u, Pad, Aligned4, Aligned4);
        if (NT_SUCCESS (Status) && !Write) {
          RtlCopyMemory (Buf + Offset, Pad, Rem);
        }
      } else {
        Status = DwSdioCmd53Dma (&Ctx->Sdio, Write, 2u, FALSE, FALSE, 0u, Buf + Offset, Aligned4, Aligned4);
      }
      if (!NT_SUCCESS (Status)) { return Status; }
      Offset += Rem;
    }
  }
  return STATUS_SUCCESS;
}

static ULONG
PollAndAckSdioInt (PBCM_HW_CTX Ctx)
{
  ULONG IntSts = 0;
  if (Ctx->SdioCoreBase == 0u) { return 0u; }
  if (!NT_SUCCESS (BackplaneRead32 (Ctx, Ctx->SdioCoreBase + SDIO_REG_INTSTATUS, &IntSts))) {
    return 0u;
  }
  if ((IntSts & I_HMB_SW_MASK) != 0u) {
    (void)BackplaneWrite32 (Ctx, Ctx->SdioCoreBase + SDIO_REG_INTSTATUS, IntSts & I_HMB_SW_MASK);
  }
  return IntSts;
}

static NTSTATUS
SdpcmRxOneFrame (PBCM_HW_CTX Ctx, PUCHAR RxBuf, ULONG RxCap, PUCHAR Chan, PUCHAR Doff, PULONG FrameLen)
{
  NTSTATUS Status;
  USHORT   HwLen, HwChk;
  UCHAR    Val;

  *Chan = 0u;
  *Doff = 0u;
  *FrameLen = 0u;

  if (RxCap < BRCMF_FIRSTREAD) { return STATUS_BUFFER_TOO_SMALL; }

  RtlZeroMemory (RxBuf, BRCMF_FIRSTREAD);
  Status = F2TransferDma (Ctx, FALSE, RxBuf, BRCMF_FIRSTREAD);
  if (!NT_SUCCESS (Status)) { return Status; }

  HwLen = (USHORT)RxBuf[0] | ((USHORT)RxBuf[1] << 8);
  HwChk = (USHORT)RxBuf[2] | ((USHORT)RxBuf[3] << 8);
  if ((HwLen == 0u) && (HwChk == 0u)) {
    return STATUS_NO_MORE_ENTRIES;
  }
  if (((USHORT)(HwLen ^ HwChk) != 0xFFFFu) || (HwLen < SDPCM_HDRLEN) || (HwLen > RxCap)) {
    OsLog ("bcmwifi: SDPCM RX bad hdr len=0x%04x chk=0x%04x", HwLen, HwChk);
    Val = SFC_RF_TERM;
    (void)DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_FRAMECTRL, &Val, NULL);
    return STATUS_DEVICE_DATA_ERROR;
  }

  if (RxBuf[9] != 0u) {
    Ctx->TxMax = RxBuf[9];
  }

  if (HwLen > BRCMF_FIRSTREAD) {
    ULONG Rem4 = ((ULONG)(HwLen - BRCMF_FIRSTREAD) + 3u) & ~3u;
    if ((BRCMF_FIRSTREAD + Rem4) > RxCap) {
      Val = SFC_RF_TERM;
      (void)DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_FRAMECTRL, &Val, NULL);
      return STATUS_BUFFER_OVERFLOW;
    }
    Status = F2TransferDma (Ctx, FALSE, RxBuf + BRCMF_FIRSTREAD, Rem4);
    if (!NT_SUCCESS (Status)) { return Status; }
  }

  *Chan     = RxBuf[5] & SDPCM_CHANNEL_MASK;
  *Doff     = RxBuf[7];
  *FrameLen = HwLen;
  return STATUS_SUCCESS;
}

static NTSTATUS
BcdcIoctl (PBCM_HW_CTX Ctx, ULONG Cmd, BOOLEAN Set, PVOID Data, ULONG DataLen, PLONG FwStatus);

static VOID
HwSecureZero (PVOID Ptr, ULONG Len)
{
  volatile UCHAR *P = (volatile UCHAR *)Ptr;
  while (Len > 0u) {
    *P++ = 0u;
    Len--;
  }
}

static VOID
ChanspecToChannelFreq (USHORT Chanspec, PULONG OutChan, PBOOLEAN OutIs5G, PULONG OutFreqMhz)
{
  ULONG   Ch   = (ULONG)(Chanspec & WL_CHANSPEC_CHAN_MASK);
  BOOLEAN Is5G = ((Chanspec & WL_CHANSPEC_BAND_MASK) == WL_CHANSPEC_BAND_5G) || (Ch > 14u);
  ULONG   Freq;

  if (Is5G) {
    Freq = 5000u + (Ch * 5u);
  } else if (Ch == 14u) {
    Freq = 2484u;
  } else if ((Ch >= 1u) && (Ch <= 13u)) {
    Freq = 2407u + (Ch * 5u);
  } else {
    Freq = 2412u;
  }
  *OutChan    = Ch;
  *OutIs5G    = Is5G;
  *OutFreqMhz = Freq;
}

static ULONG
RssiToQuality (LONG Rssi)
{
  if (Rssi <= -100) { return 0u; }
  if (Rssi >= -50)  { return 100u; }
  return (ULONG)(2 * (Rssi + 100));
}

static VOID
UpsertBssFromEscan (PBCM_HW_CTX Ctx, const UCHAR *Data, ULONG DataLen)
{
  const BCMF_ESCAN_RESULT_HEADER *Hdr;
  ULONG Off;

  if ((Ctx->BssCache == NULL) || (DataLen < sizeof (BCMF_ESCAN_RESULT_HEADER))) {
    return;
  }
  Hdr = (const BCMF_ESCAN_RESULT_HEADER *)Data;
  if ((Hdr->Buflen < sizeof (BCMF_ESCAN_RESULT_HEADER)) || (Hdr->Buflen > DataLen)) {
    return;
  }

  Off = sizeof (BCMF_ESCAN_RESULT_HEADER);
  for (ULONG Idx = 0u; Idx < Hdr->BssCount; Idx++) {
    BCMF_BSS_INFO_LE Info;
    BCM_BSS_ENTRY    Entry;
    LARGE_INTEGER    SysTime;
    KIRQL            Irql;
    ULONG            FoundIdx = BCM_BSS_MAX_ENTRIES;
    ULONG            WeakestIdx = 0u;
    LONG             WeakestRssi = 0x7FFFFFFF;

    if ((Off + sizeof (BCMF_BSS_INFO_LE)) > Hdr->Buflen) {
      break;
    }
    RtlCopyMemory (&Info, Data + Off, sizeof (Info));
    if ((Info.Length < sizeof (BCMF_BSS_INFO_LE)) || ((Off + Info.Length) > Hdr->Buflen)) {
      break;
    }

    RtlZeroMemory (&Entry, sizeof (Entry));
    RtlCopyMemory (Entry.Bssid, Info.Bssid, 6u);
    Entry.SsidLen = (Info.SsidLen <= 32u) ? (ULONG)Info.SsidLen : 32u;
    if (Entry.SsidLen > 0u) {
      RtlCopyMemory (Entry.Ssid, Info.Ssid, Entry.SsidLen);
    }
    ChanspecToChannelFreq (Info.Chanspec, &Entry.Channel, &Entry.Is5G, &Entry.FreqMhz);
    Entry.Rssi          = (LONG)Info.Rssi;
    Entry.LinkQuality   = RssiToQuality (Entry.Rssi);
    Entry.BeaconPeriod  = (Info.BeaconPeriod != 0u) ? Info.BeaconPeriod : 100u;
    Entry.Capability    = Info.Capability;
    KeQuerySystemTime (&SysTime);
    Entry.HostTimestamp = (ULONGLONG)SysTime.QuadPart;

    if ((Info.IeLength > 0u) && (Info.IeOffset >= sizeof (BCMF_BSS_INFO_LE)) &&
        ((Info.IeOffset + Info.IeLength) <= Info.Length)) {
      ULONG CopyLen = (Info.IeLength <= BCM_BSS_MAX_IES) ? Info.IeLength : BCM_BSS_MAX_IES;
      RtlCopyMemory (Entry.Ies, Data + Off + Info.IeOffset, CopyLen);
      Entry.IeLen = CopyLen;
    } else if (Entry.SsidLen <= 32u) {
      Entry.Ies[0] = 0u;
      Entry.Ies[1] = (UCHAR)Entry.SsidLen;
      if (Entry.SsidLen > 0u) {
        RtlCopyMemory (Entry.Ies + 2u, Entry.Ssid, Entry.SsidLen);
      }
      Entry.IeLen = 2u + Entry.SsidLen;
    }

    KeAcquireSpinLock (&Ctx->BssLock, &Irql);
    for (ULONG i = 0u; i < Ctx->BssCount; i++) {
      if (RtlCompareMemory (Ctx->BssCache[i].Bssid, Entry.Bssid, 6u) == 6u) {
        FoundIdx = i;
        break;
      }
      if (Ctx->BssCache[i].Rssi < WeakestRssi) {
        WeakestRssi = Ctx->BssCache[i].Rssi;
        WeakestIdx  = i;
      }
    }
    if (FoundIdx < Ctx->BssCount) {
      Ctx->BssCache[FoundIdx] = Entry;
    } else if (Ctx->BssCount < BCM_BSS_MAX_ENTRIES) {
      Ctx->BssCache[Ctx->BssCount++] = Entry;
    } else if (Entry.Rssi > WeakestRssi) {
      Ctx->BssCache[WeakestIdx] = Entry;
    }
    KeReleaseSpinLock (&Ctx->BssLock, Irql);

    Off += Info.Length;
  }
}

static VOID
EnqueueEapolRx (PBCM_HW_CTX Ctx, const UCHAR *EthFrame, ULONG EthLen)
{
  ULONG Slot;

  if ((EthLen > sizeof (Ctx->EapolQ[0])) || (Ctx->EapolQCount >= RTL_NUMBER_OF (Ctx->EapolQ))) {
    OsLog ("bcmwifi: EAPOL RX drop len=%lu qcnt=%lu", EthLen, Ctx->EapolQCount);
    return;
  }
  Slot = Ctx->EapolQTail;
  RtlCopyMemory (Ctx->EapolQ[Slot], EthFrame, EthLen);
  Ctx->EapolQLen[Slot] = EthLen;
  Ctx->EapolQTail      = (Slot + 1u) % RTL_NUMBER_OF (Ctx->EapolQ);
  Ctx->EapolQCount++;
}

static ULONGLONG
QueryTimeMs (VOID)
{
  return KeQueryInterruptTime () / 10000ULL;
}

static VOID
IndicateLinkChange (PBCM_HW_CTX Ctx, BOOLEAN Up)
{
  ULONG  RateUnits500K = 0;
  ULONG  RateBps = 54000000u;
  UCHAR  Bssid[6];

  if (Up == Ctx->IndicatedUp) {
    return;
  }

  Ctx->IndicatedUp = Up;
  if (Up) {
    RtlZeroMemory (Bssid, sizeof (Bssid));
    if (NT_SUCCESS (BcdcIoctl (Ctx, BRCMF_C_GET_BSSID, FALSE, Bssid, sizeof (Bssid), NULL))) {
      RtlCopyMemory (Ctx->Bssid, Bssid, 6u);
    }
    if (NT_SUCCESS (BcdcIoctl (Ctx, BRCMF_C_GET_RATE, FALSE, &RateUnits500K, sizeof (RateUnits500K), NULL)) &&
        (RateUnits500K > 0u) && (RateUnits500K <= 2000u)) {
      RateBps = RateUnits500K * 500000u;
    }
    Ctx->LinkSpeedBps = RateBps;
    OsLog ("bcmwifi: J4 PASS link up ssid=\"%s\" bssid=%02x:%02x:%02x:%02x:%02x:%02x rate=%lu Mbps",
           Ctx->TargetSsid,
           Ctx->Bssid[0], Ctx->Bssid[1], Ctx->Bssid[2],
           Ctx->Bssid[3], Ctx->Bssid[4], Ctx->Bssid[5],
           RateBps / 1000000u);
    if (Ctx->Callbacks.OnLinkEvent != NULL) {
      Ctx->Callbacks.OnLinkEvent (Ctx->MiniportCtx, TRUE, RateBps, Ctx->Bssid);
    }
  } else {
    Ctx->LinkSpeedBps = 0u;
    OsLog ("bcmwifi: J4 link down");
    if (Ctx->Callbacks.OnLinkEvent != NULL) {
      Ctx->Callbacks.OnLinkEvent (Ctx->MiniportCtx, FALSE, 0u, NULL);
    }
  }
}

static VOID
EnqueueNativeEvent (
  PBCM_HW_CTX            Ctx,
  BCM_HW_NATIVE_EV_TYPE  Type,
  const UCHAR            *BssidOpt,
  ULONG                  Status,
  ULONG                  Reason
  )
{
  ULONG                Slot;
  BCM_HW_NATIVE_EVENT  *Ev;

  if (Ctx->NativeEvCount >= RTL_NUMBER_OF (Ctx->NativeEvQ)) {
    OsLog ("bcmwifi: NATIVE EV drop type=%u cnt=%lu", (ULONG)Type, Ctx->NativeEvCount);
    return;
  }
  Slot = Ctx->NativeEvTail;
  Ev   = &Ctx->NativeEvQ[Slot];
  RtlZeroMemory (Ev, sizeof (*Ev));
  Ev->Type   = Type;
  Ev->Status = Status;
  Ev->Reason = Reason;
  if (BssidOpt != NULL) {
    RtlCopyMemory (Ev->Bssid, BssidOpt, 6u);
  }
  Ctx->NativeEvTail = (Slot + 1u) % RTL_NUMBER_OF (Ctx->NativeEvQ);
  Ctx->NativeEvCount++;
}

static VOID
HandleFirmwareEvent (PBCM_HW_CTX Ctx, const UCHAR *Payload, ULONG Len, BOOLEAN BcdcAlreadyPulled)
{
  ULONG                Offset = 0;
  const BCMF_EVENT_PKT *Ev;
  USHORT               EvFlags;
  ULONG                EvType, EvStatus, EvReason;

  if (Len < sizeof (BCMF_EVENT_PKT)) {
    return;
  }

  if (!BcdcAlreadyPulled && (Len >= (sizeof (BCMF_BCDC_HEADER) + sizeof (BCMF_EVENT_PKT)))) {
    const BCMF_BCDC_HEADER *Bcdc = (const BCMF_BCDC_HEADER *)Payload;
    ULONG Pull = sizeof (BCMF_BCDC_HEADER) + ((ULONG)Bcdc->DataOffset * 4u);
    if ((Pull + sizeof (BCMF_EVENT_PKT)) <= Len) {
      const BCMF_EVENT_PKT *Cand = (const BCMF_EVENT_PKT *)(Payload + Pull);
      if ((Be16 (Cand->Eth.ProtoBe) == BRCMF_ETH_P_LINK_CTL) &&
          (Cand->Hdr.Oui[0] == 0x00u) && (Cand->Hdr.Oui[1] == 0x10u) && (Cand->Hdr.Oui[2] == 0x18u)) {
        Offset = Pull;
      }
    }
  }

  Ev = (const BCMF_EVENT_PKT *)(Payload + Offset);
  if ((Be16 (Ev->Eth.ProtoBe) != BRCMF_ETH_P_LINK_CTL) ||
      (Ev->Hdr.Oui[0] != 0x00u) || (Ev->Hdr.Oui[1] != 0x10u) || (Ev->Hdr.Oui[2] != 0x18u)) {
    return;
  }

  EvFlags  = Be16 (Ev->Msg.FlagsBe);
  EvType   = Be32 (Ev->Msg.EventTypeBe);
  EvStatus = Be32 (Ev->Msg.StatusBe);
  EvReason = Be32 (Ev->Msg.ReasonBe);

  if (Ctx->EventLogCount < 64u) {
    Ctx->EventLogCount++;
    OsLog ("bcmwifi: EV type=%lu st=%lu rsn=%lu flg=0x%x bssid=%02x:%02x:%02x:%02x:%02x:%02x",
           EvType, EvStatus, EvReason, EvFlags,
           Ev->Msg.Addr[0], Ev->Msg.Addr[1], Ev->Msg.Addr[2],
           Ev->Msg.Addr[3], Ev->Msg.Addr[4], Ev->Msg.Addr[5]);
  }

  if (Ctx->NativeMode) {
    switch (EvType) {
      case BRCMF_E_ASSOC_REQ_IE: {
        ULONG EvDataLen = Be32 (Ev->Msg.DatalenBe);
        ULONG HdrEnd    = Offset + sizeof (BCMF_EVENT_PKT);
        if ((EvDataLen > 0u) && (HdrEnd < Len) && ((Len - HdrEnd) >= EvDataLen)) {
          ULONG CopyLen = (EvDataLen <= BCM_ASSOC_MAX_IES) ? EvDataLen : BCM_ASSOC_MAX_IES;
          RtlCopyMemory (Ctx->CachedReqIes, Payload + HdrEnd, CopyLen);
          Ctx->CachedReqIeLen = CopyLen;
        }
        break;
      }

      case BRCMF_E_ASSOC_RESP_IE: {
        ULONG EvDataLen = Be32 (Ev->Msg.DatalenBe);
        ULONG HdrEnd    = Offset + sizeof (BCMF_EVENT_PKT);
        if ((EvDataLen > 0u) && (HdrEnd < Len) && ((Len - HdrEnd) >= EvDataLen)) {
          ULONG CopyLen = (EvDataLen <= BCM_ASSOC_MAX_IES) ? EvDataLen : BCM_ASSOC_MAX_IES;
          RtlCopyMemory (Ctx->CachedRespIes, Payload + HdrEnd, CopyLen);
          Ctx->CachedRespIeLen = CopyLen;
        }
        break;
      }

      case BRCMF_E_LINK:
        if ((EvFlags & WLC_EVENT_MSG_LINK) != 0u) {
          BOOLEAN EvNonZero   = (RtlCompareMemory (Ev->Msg.Addr, "\x00\x00\x00\x00\x00\x00", 6u) != 6u);
          BOOLEAN LastNonZero = (RtlCompareMemory (Ctx->NativeLastBssid, "\x00\x00\x00\x00\x00\x00", 6u) != 6u);
          if (EvNonZero) {
            RtlCopyMemory (Ctx->Bssid, Ev->Msg.Addr, 6u);
          }
          if (Ctx->NativeAssociated) {
            if (EvNonZero && LastNonZero &&
                (RtlCompareMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u) != 6u)) {
              RtlCopyMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u);
              EnqueueNativeEvent (Ctx, BcmHwEvRoam, Ev->Msg.Addr, EvStatus, EvReason);
            } else if (EvNonZero && !LastNonZero) {
              RtlCopyMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u);
            }
          } else {
            Ctx->NativeConnecting = FALSE;
            Ctx->NativeAssociated = TRUE;
            RtlCopyMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u);
            EnqueueNativeEvent (Ctx, BcmHwEvAssocOk, Ev->Msg.Addr, EvStatus, EvReason);
          }
        } else {
          if (Ctx->NativeAssociated) {
            Ctx->NativeAssociated = FALSE;
            EnqueueNativeEvent (Ctx, BcmHwEvDisassoc, Ctx->NativeLastBssid, EvStatus, EvReason);
          }
        }
        break;

      case BRCMF_E_ROAM:
        if ((EvStatus == BRCMF_E_STATUS_SUCCESS) && Ctx->NativeAssociated &&
            (RtlCompareMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u) != 6u)) {
          RtlCopyMemory (Ctx->Bssid, Ev->Msg.Addr, 6u);
          RtlCopyMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u);
          EnqueueNativeEvent (Ctx, BcmHwEvRoam, Ev->Msg.Addr, EvStatus, EvReason);
        }
        break;

      case BRCMF_E_DEAUTH_IND:
      case BRCMF_E_DISASSOC_IND:
        if (Ctx->NativeAssociated) {
          Ctx->NativeAssociated = FALSE;
          EnqueueNativeEvent (Ctx, BcmHwEvDisassoc, Ev->Msg.Addr, EvStatus, EvReason);
        } else if (Ctx->NativeConnecting) {
          Ctx->NativeConnecting = FALSE;
          EnqueueNativeEvent (Ctx, BcmHwEvAssocFail, Ev->Msg.Addr, EvStatus, EvReason);
        }
        break;

      case BRCMF_E_SET_SSID:
        if (EvStatus == BRCMF_E_STATUS_SUCCESS) {
          if (Ctx->NativeConnecting && !Ctx->NativeAssociated) {
            Ctx->NativeConnecting = FALSE;
            Ctx->NativeAssociated = TRUE;
            RtlCopyMemory (Ctx->Bssid, Ev->Msg.Addr, 6u);
            RtlCopyMemory (Ctx->NativeLastBssid, Ev->Msg.Addr, 6u);
            EnqueueNativeEvent (Ctx, BcmHwEvAssocOk, Ev->Msg.Addr, EvStatus, EvReason);
          }
        } else if (Ctx->NativeConnecting) {
          Ctx->NativeConnecting = FALSE;
          EnqueueNativeEvent (Ctx, BcmHwEvAssocFail, Ev->Msg.Addr, EvStatus, EvReason);
        }
        break;

      case BRCMF_E_ESCAN_RESULT: {
        ULONG EvDataLen = Be32 (Ev->Msg.DatalenBe);
        ULONG HdrEnd    = Offset + sizeof (BCMF_EVENT_PKT);
        if ((EvDataLen > 0u) && (HdrEnd < Len) && ((Len - HdrEnd) >= EvDataLen)) {
          UpsertBssFromEscan (Ctx, Payload + HdrEnd, EvDataLen);
        }
        if (EvStatus != BRCMF_E_STATUS_PARTIAL) {
          Ctx->ScanInProgress       = FALSE;
          Ctx->ScanPendingStatus    = STATUS_SUCCESS;
          Ctx->ScanCompletedPending = TRUE;
        }
        break;
      }

      case BRCMF_E_SCAN_COMPLETE:
        Ctx->ScanInProgress       = FALSE;
        Ctx->ScanPendingStatus    = STATUS_SUCCESS;
        Ctx->ScanCompletedPending = TRUE;
        break;

      default:
        break;
    }
    return;
  }

  switch (EvType) {
    case BRCMF_E_LINK:
      if ((EvFlags & WLC_EVENT_MSG_LINK) != 0u) {
        Ctx->RawLinkUp       = TRUE;
        Ctx->RawLinkUpTimeMs = QueryTimeMs ();
        RtlCopyMemory (Ctx->Bssid, Ev->Msg.Addr, 6u);
        if (!Ctx->UsePsk || Ctx->SupKeyed) {
          Ctx->PendingIndicateUp = TRUE;
        } else if (!Ctx->AssocReqIeCaptured) {
          Ctx->PendingAssocIeQuery = TRUE;
        }
      } else {
        Ctx->RawLinkUp           = FALSE;
        Ctx->SupKeyed            = FALSE;
        Ctx->PendingIndicateUp   = FALSE;
        Ctx->PendingIndicateDown = TRUE;
      }
      break;

    case BRCMF_E_ASSOC_REQ_IE: {
      ULONG EvDataLen = Be32 (Ev->Msg.DatalenBe);
      ULONG HdrEnd    = Offset + sizeof (BCMF_EVENT_PKT);
      if (Ctx->UsePsk && (EvDataLen >= 6u) && (HdrEnd < Len) && ((Len - HdrEnd) >= EvDataLen)) {
        UCHAR RsnBuf[WPA2_MAX_RSN_IE_LEN];
        ULONG RsnLen = 0u;
        if (Wpa2FindRsnIeInTlvs (Payload + HdrEnd, EvDataLen, RsnBuf, sizeof (RsnBuf), &RsnLen)) {
          Wpa2UpdateRsnIe (&Ctx->Wpa2, RsnBuf, RsnLen);
          Ctx->AssocReqIeCaptured = TRUE;
        }
      }
      break;
    }

    case BRCMF_E_PSK_SUP:
      if (EvStatus == BRCMF_E_STATUS_SUP_KEYED) {
        Ctx->SupKeyed = TRUE;
        if (Ctx->RawLinkUp) {
          Ctx->PendingIndicateUp = TRUE;
        }
      } else if ((EvStatus == WLC_E_SUP_GRP_KEY_CIPHER) || (EvReason == WLC_E_SUP_GRP_KEY_CIPHER)) {
        Ctx->NeedTkipRetry = TRUE;
      }
      break;

    case BRCMF_E_DEAUTH_IND:
    case BRCMF_E_DISASSOC_IND:
      Ctx->RawLinkUp           = FALSE;
      Ctx->SupKeyed            = FALSE;
      Ctx->PendingIndicateUp   = FALSE;
      Ctx->PendingIndicateDown = TRUE;
      break;

    case BRCMF_E_SET_SSID:
      if (EvStatus != BRCMF_E_STATUS_SUCCESS) {
        Ctx->RawLinkUp           = FALSE;
        Ctx->SupKeyed            = FALSE;
        Ctx->PendingIndicateUp   = FALSE;
        Ctx->PendingIndicateDown = TRUE;
        if (Ctx->UsePsk && !Ctx->AllowTkipGroup) {
          Ctx->NeedTkipRetry = TRUE;
        }
      }
      break;

    case BRCMF_E_ESCAN_RESULT: {
      ULONG EvDataLen = Be32 (Ev->Msg.DatalenBe);
      ULONG HdrEnd    = Offset + sizeof (BCMF_EVENT_PKT);
      if ((EvDataLen > 0u) && (HdrEnd < Len) && ((Len - HdrEnd) >= EvDataLen)) {
        UpsertBssFromEscan (Ctx, Payload + HdrEnd, EvDataLen);
      }
      if (EvStatus != BRCMF_E_STATUS_PARTIAL) {
        Ctx->ScanInProgress       = FALSE;
        Ctx->ScanPendingStatus    = STATUS_SUCCESS;
        Ctx->ScanCompletedPending = TRUE;
      }
      break;
    }

    case BRCMF_E_SCAN_COMPLETE:
      Ctx->ScanInProgress       = FALSE;
      Ctx->ScanPendingStatus    = STATUS_SUCCESS;
      Ctx->ScanCompletedPending = TRUE;
      break;

    default:
      break;
  }
}

static VOID
DispatchRxFrame (PBCM_HW_CTX Ctx, const UCHAR *RxBuf, UCHAR Chan, UCHAR Doff, ULONG FrameLen)
{
  const UCHAR *Payload;
  ULONG        PayLen;

  if ((Doff < SDPCM_HDRLEN) || (Doff > FrameLen)) {
    return;
  }
  Payload = RxBuf + Doff;
  PayLen  = FrameLen - Doff;

  if (Chan == SDPCM_EVENT_CHANNEL) {
    HandleFirmwareEvent (Ctx, Payload, PayLen, FALSE);
    return;
  }

  if (Chan == SDPCM_DATA_CHANNEL) {
    const BCMF_BCDC_HEADER *Bcdc;
    ULONG Pull;
    const UCHAR *Eth;
    ULONG EthLen;

    if (PayLen < sizeof (BCMF_BCDC_HEADER)) {
      return;
    }
    Bcdc = (const BCMF_BCDC_HEADER *)Payload;
    if (((Bcdc->Flags & BCDC_FLAG_VER_MASK) >> BCDC_FLAG_VER_SHIFT) != BCDC_PROTO_VER) {
      return;
    }
    Pull = sizeof (BCMF_BCDC_HEADER) + ((ULONG)Bcdc->DataOffset * 4u);
    if (Pull >= PayLen) {
      return;
    }
    if ((Bcdc->Flags & BCDC_FLAG_EVENT_MSG) != 0u) {
      HandleFirmwareEvent (Ctx, Payload + Pull, PayLen - Pull, TRUE);
      return;
    }
    Eth    = Payload + Pull;
    EthLen = PayLen - Pull;
    if (EthLen < 14u) {
      return;
    }

    // Mode J4b uniquement : intercepter EAPOL-Key (0x888E) pour le supplicant hote.
    // En mode Native 802.11 (J5b), laisser nwifi.sys recevoir les trames EAPOL.
    if ((Eth[12] == (UCHAR)(BRCMF_ETH_P_PAE >> 8)) &&
        (Eth[13] == (UCHAR)(BRCMF_ETH_P_PAE & 0xFFu))) {
      if (!Ctx->NativeMode) {
        OsLog ("bcmwifi: EAPOL RX len=%lu", EthLen);
        EnqueueEapolRx (Ctx, Eth, EthLen);
        return;
      }
      OsLog ("bcmwifi: NATIVE EAPOL RX len=%lu", EthLen);
    }

    if (Ctx->RxDataLogCount < 5u) {
      Ctx->RxDataLogCount++;
      OsLog ("bcmwifi: RX 802.3 #%lu len=%lu type=%02x%02x",
             Ctx->RxDataLogCount, EthLen, Eth[12], Eth[13]);
    }
    if (Ctx->Callbacks.OnRxEthFrame != NULL) {
      Ctx->Callbacks.OnRxEthFrame (Ctx->MiniportCtx, Eth, EthLen);
    }
  }
}

static VOID
SdpcmWaitTxCredits (PBCM_HW_CTX Ctx, BOOLEAN DrainDuringWait)
{
  ULONG Elapsed;

  for (Elapsed = 0; Elapsed < 200u; Elapsed += 2u) {
    UCHAR Credit = (UCHAR)(Ctx->TxMax - Ctx->TxSeq);
    UCHAR Chan = 0, Doff = 0;
    ULONG FrameLen = 0;

    if ((Credit != 0u) && (Credit < 0x80u)) {
      return;
    }
    if (DrainDuringWait) {
      (void)PollAndAckSdioInt (Ctx);
      if (NT_SUCCESS (SdpcmRxOneFrame (Ctx, Ctx->RxBuf, HW_RX_BUF_BYTES, &Chan, &Doff, &FrameLen))) {
        DispatchRxFrame (Ctx, Ctx->RxBuf, Chan, Doff, FrameLen);
        continue;
      }
    }
    SleepMs (2);
  }
}

static NTSTATUS
BcdcIoctl (PBCM_HW_CTX Ctx, ULONG Cmd, BOOLEAN Set, PVOID Data, ULONG DataLen, PLONG FwStatus)
{
  NTSTATUS       Status;
  ULONG          BodyLen, TotalLen, Elapsed;
  USHORT         ReqId;
  BCMF_BCDC_DCMD *Dcmd;

  if (FwStatus != NULL) { *FwStatus = 0; }
  if ((DataLen > 0u) && (Data == NULL)) { return STATUS_INVALID_PARAMETER; }
  if ((SDPCM_HDRLEN + sizeof (BCMF_BCDC_DCMD) + DataLen) > HW_TX_BUF_BYTES) {
    return STATUS_BUFFER_OVERFLOW;
  }

  SdpcmWaitTxCredits (Ctx, TRUE);

  RtlZeroMemory (Ctx->TxBuf, SDPCM_HDRLEN + sizeof (BCMF_BCDC_DCMD) + DataLen + 4u);
  ReqId = ++Ctx->DcmdReqId;
  if (ReqId == 0u) { ReqId = ++Ctx->DcmdReqId; }

  BodyLen  = sizeof (BCMF_BCDC_DCMD) + DataLen;
  TotalLen = (SDPCM_HDRLEN + BodyLen + 3u) & ~3u;

  Ctx->TxBuf[0]  = (UCHAR)(TotalLen & 0xFFu);
  Ctx->TxBuf[1]  = (UCHAR)((TotalLen >> 8) & 0xFFu);
  Ctx->TxBuf[2]  = (UCHAR)((~TotalLen) & 0xFFu);
  Ctx->TxBuf[3]  = (UCHAR)(((~TotalLen) >> 8) & 0xFFu);
  Ctx->TxBuf[4]  = Ctx->TxSeq++;
  Ctx->TxBuf[5]  = SDPCM_CONTROL_CHANNEL;
  Ctx->TxBuf[6]  = 0u;
  Ctx->TxBuf[7]  = SDPCM_HDRLEN;

  Dcmd         = (BCMF_BCDC_DCMD *)(Ctx->TxBuf + SDPCM_HDRLEN);
  Dcmd->Cmd    = Cmd;
  Dcmd->Len    = DataLen;
  Dcmd->Flags  = ((ULONG)ReqId << BCDC_DCMD_ID_SHIFT) | (Set ? BCDC_DCMD_SET : 0u);
  Dcmd->Status = 0u;
  if (DataLen > 0u) {
    RtlCopyMemory (Ctx->TxBuf + SDPCM_HDRLEN + sizeof (BCMF_BCDC_DCMD), Data, DataLen);
  }

  Status = F2TransferDma (Ctx, TRUE, Ctx->TxBuf, TotalLen);
  if (Set && (DataLen > 0u)) {
    HwSecureZero (Ctx->TxBuf + SDPCM_HDRLEN + sizeof (BCMF_BCDC_DCMD), DataLen);
  }
  if (!NT_SUCCESS (Status)) {
    LogSdioError (Ctx, "BCDC TX", TRUE, Cmd, Status);
    return Status;
  }

  for (Elapsed = 0; Elapsed < 2500u; Elapsed += 5u) {
    ULONG IntSts = PollAndAckSdioInt (Ctx);
    UCHAR Chan = 0, Doff = 0;
    ULONG FrameLen = 0;

    if (((IntSts & I_HMB_FRAME_IND) == 0u) && ((Elapsed % 20u) != 0u)) {
      SleepMs (5);
      continue;
    }

    for (;;) {
      NTSTATUS RxSt = SdpcmRxOneFrame (Ctx, Ctx->RxBuf, HW_RX_BUF_BYTES, &Chan, &Doff, &FrameLen);
      if (RxSt == STATUS_NO_MORE_ENTRIES) { break; }
      if (!NT_SUCCESS (RxSt)) { return RxSt; }
      if ((Doff < SDPCM_HDRLEN) || (Doff > FrameLen)) { continue; }

      if (Chan == SDPCM_CONTROL_CHANNEL) {
        ULONG PayLen = FrameLen - Doff;
        if (PayLen >= sizeof (BCMF_BCDC_DCMD)) {
          const BCMF_BCDC_DCMD *Resp = (const BCMF_BCDC_DCMD *)(Ctx->RxBuf + Doff);
          USHORT RespId = (USHORT)((Resp->Flags & BCDC_DCMD_ID_MASK) >> BCDC_DCMD_ID_SHIFT);
          if (RespId == ReqId) {
            ULONG CopyLen = PayLen - sizeof (BCMF_BCDC_DCMD);
            if (CopyLen > DataLen) { CopyLen = DataLen; }
            if (!Set && (CopyLen > 0u) && (Data != NULL)) {
              RtlCopyMemory (Data, Ctx->RxBuf + Doff + sizeof (BCMF_BCDC_DCMD), CopyLen);
            }
            if (FwStatus != NULL) { *FwStatus = (LONG)Resp->Status; }
            return ((Resp->Flags & BCDC_DCMD_ERROR) != 0u) ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
          }
        }
      } else {
        DispatchRxFrame (Ctx, Ctx->RxBuf, Chan, Doff, FrameLen);
      }
    }
    SleepMs (5);
  }
  return STATUS_IO_TIMEOUT;
}

static NTSTATUS
BcdcIovarGet (PBCM_HW_CTX Ctx, const CHAR *Name, PVOID OutBuf, ULONG OutLen, PLONG FwStatus)
{
  size_t   NameLen = strlen (Name) + 1u;
  ULONG    XferLen;
  NTSTATUS Status;

  if ((NameLen > sizeof (Ctx->IovarBuf)) || (OutLen > sizeof (Ctx->IovarBuf))) {
    return STATUS_BUFFER_OVERFLOW;
  }
  XferLen = ((ULONG)NameLen > OutLen) ? (ULONG)NameLen : OutLen;
  RtlZeroMemory (Ctx->IovarBuf, XferLen);
  RtlCopyMemory (Ctx->IovarBuf, Name, NameLen);

  Status = BcdcIoctl (Ctx, BRCMF_C_GET_VAR, FALSE, Ctx->IovarBuf, XferLen, FwStatus);
  if (NT_SUCCESS (Status) && (OutLen > 0u) && (OutBuf != NULL)) {
    RtlCopyMemory (OutBuf, Ctx->IovarBuf, OutLen);
  }
  HwSecureZero (Ctx->IovarBuf, XferLen);
  return Status;
}

static NTSTATUS
BcdcIovarSet (PBCM_HW_CTX Ctx, const CHAR *Name, const VOID *ValBuf, ULONG ValLen, PLONG FwStatus)
{
  size_t   NameLen = strlen (Name) + 1u;
  ULONG    Total = (ULONG)NameLen + ValLen;
  NTSTATUS Status;

  if (Total > sizeof (Ctx->IovarBuf)) {
    return STATUS_BUFFER_OVERFLOW;
  }
  RtlZeroMemory (Ctx->IovarBuf, Total);
  RtlCopyMemory (Ctx->IovarBuf, Name, NameLen);
  if ((ValLen > 0u) && (ValBuf != NULL)) {
    RtlCopyMemory (Ctx->IovarBuf + NameLen, ValBuf, ValLen);
  }
  Status = BcdcIoctl (Ctx, BRCMF_C_SET_VAR, TRUE, Ctx->IovarBuf, Total, FwStatus);
  HwSecureZero (Ctx->IovarBuf, Total);
  return Status;
}

//
// ---------------------------------------------------------------------------
// Initialisation J1c + J2c + J3 WLC_UP/MAC/events
// ---------------------------------------------------------------------------
//

static NTSTATUS
BringUpChipAndFirmware (PBCM_HW_CTX Ctx)
{
  NTSTATUS         Status;
  ULONG            CiuHz, Resp = 0, Ocr, Tries;
  USHORT           Rca = 0;
  UCHAR            IoEx = 0, IoRx = 0, Csr = 0, BusIf = 0, Val0 = 0;
  PUCHAR           FwBuf = NULL, NvRaw = NULL, NvImg = NULL;
  ULONG            FwLen = 0, NvRawLen = 0, NvImgLen = 0, NvToken = 0;
  ULONG            RamBase = BCM4354_RAM_BASE, RamSize = BCM4354_RAM_SIZE_FALLBACK;
  ULONG            FailAddr = 0, ReadBackToken = 0, RstVec = 0, ShAddr = 0;
  BCMA_CORE_ADDRS  Cores;
  UCHAR            VerifyBuf[64];
  BCMF_SDPCM_SHARED Shared;
  ULONG            WlcVer = 0, ValU32;
  LONG             FwSt = 0;
  BCMF_FIL_COUNTRY_LE Country;
  UCHAR            EventMask[BRCMF_EVENTING_MASK_LEN];
  ULONGLONG        BootMs;

  // Garde SMP partage HSI2C3 avec rmi4hid : attendre au moins 20 s depuis le boot.
  BootMs = QueryTimeMs ();
  if (BootMs < 20000ULL) {
    ULONG WaitMs = (ULONG)(20000ULL - BootMs);
    OsLog ("bcmwifi: J4 attente SMP %lu ms (uptime %lu ms)", WaitMs, (ULONG)BootMs);
    SleepMs (WaitMs);
  }

  ConfigurePmic32k (Ctx);
  WlanBoardReset (Ctx);
  CiuHz = Mmc1ClockInit (Ctx);
  OsLog ("bcmwifi: GPY7(7) reset OK, sclk_mmc1=%lu Hz", CiuHz);

  Status = DwSdioInit (&Ctx->Sdio, Ctx->DwmciBase, CiuHz);
  if (!NT_SUCCESS (Status)) { return Status; }
  Ctx->SdioInited  = TRUE;
  Ctx->CurSbWindow = 0xFFFFFFFFu;
  ConfigureDwmci1Smu (Ctx);

  {
    UCHAR AbortVal = SDIO_ABORT_RESET;
    (void)DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_ABORT, &AbortVal, NULL);
    SleepMs (2);
  }
  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_GO_IDLE_STATE, 0u, FALSE, FALSE, TRUE, NULL);
  if (!NT_SUCCESS (Status)) { return Status; }
  SleepMs (2);

  Status = DwSdioSendCmd (&Ctx->Sdio, SDIO_CMD_SEND_OP_COND, 0u, TRUE, FALSE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) { return Status; }
  Ocr = Resp & SDIO_R4_OCR_MASK;
  if (Ocr == 0u) { Ocr = SDIO_OCR_3V2_3V4; }

  for (Tries = 0; Tries < 100u; Tries++) {
    Status = DwSdioSendCmd (&Ctx->Sdio, SDIO_CMD_SEND_OP_COND, Ocr & SDIO_OCR_3V2_3V4, TRUE, FALSE, FALSE, &Resp);
    if (NT_SUCCESS (Status) && ((Resp & SDIO_R4_READY) != 0u)) { break; }
    SleepMs (10);
  }
  if (!NT_SUCCESS (Status) || ((Resp & SDIO_R4_READY) == 0u)) { return STATUS_IO_TIMEOUT; }

  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_SEND_RELATIVE_ADDR, 0u, TRUE, TRUE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) { return Status; }
  Rca = (USHORT)((Resp >> 16) & 0xFFFFu);

  Status = DwSdioSendCmd (&Ctx->Sdio, SD_CMD_SELECT_CARD, (ULONG)Rca << 16, TRUE, TRUE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) { return Status; }

  IoEx = SDIO_FUNC1_MASK;
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_IOEx, &IoEx, NULL);
  if (!NT_SUCCESS (Status)) { return Status; }
  for (Tries = 0; Tries < 50u; Tries++) {
    Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_IORx, &IoRx, NULL);
    if (NT_SUCCESS (Status) && ((IoRx & SDIO_FUNC1_MASK) != 0u)) { break; }
    SleepMs (5);
  }
  if ((IoRx & SDIO_FUNC1_MASK) == 0u) { return STATUS_IO_TIMEOUT; }

  Csr = SBSDIO_FORCE_ALP | SBSDIO_ALP_AVAIL_REQ;
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
  if (!NT_SUCCESS (Status)) { return Status; }
  for (Tries = 0; Tries < 50u; Tries++) {
    Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 1u, SBSDIO_FUNC1_CHIPCLKCSR, &Csr, NULL);
    if (NT_SUCCESS (Status) && ((Csr & SBSDIO_ALP_AVAIL) != 0u)) { break; }
    SleepMs (2);
  }
  if ((Csr & SBSDIO_ALP_AVAIL) == 0u) { return STATUS_IO_TIMEOUT; }

  Status = LoadSystemBlob (BCMWIFI_FW_PATH, &FwBuf, &FwLen);
  if (!NT_SUCCESS (Status) || (FwLen < 64u)) {
    OsLog ("bcmwifi: FW load failed st=0x%08lx", Status);
    goto Exit;
  }
  Status = LoadSystemBlob (BCMWIFI_NVRAM_PATH, &NvRaw, &NvRawLen);
  if (!NT_SUCCESS (Status) || (NvRawLen == 0u)) {
    OsLog ("bcmwifi: NVRAM load failed st=0x%08lx", Status);
    goto Exit;
  }
  Status = BuildNvramImage (NvRaw, NvRawLen, &NvImg, &NvImgLen, &NvToken);
  ExFreePoolWithTag (NvRaw, BCMWIFI_POOL_TAG);
  NvRaw = NULL;
  if (!NT_SUCCESS (Status)) { goto Exit; }

  (void)DwSdioCmd52 (&Ctx->Sdio, TRUE, 1u, SBSDIO_FUNC1_SDIOPULLUP, &Val0, NULL);
  Status = RequestHtClock (&Ctx->Sdio, &Csr);
  if (!NT_SUCCESS (Status)) { goto Exit; }

  Status = ScanDmpErom (Ctx, &Cores);
  if (!NT_SUCCESS (Status)) { goto Exit; }
  Status = QueryCr4RamSize (Ctx, Cores.Cr4Base, &RamSize);
  if (!NT_SUCCESS (Status) || ((FwLen + NvImgLen + 64u) > RamSize)) {
    if (NT_SUCCESS (Status)) { Status = STATUS_INSUFFICIENT_RESOURCES; }
    goto Exit;
  }

  Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_BUS_IF, &BusIf, NULL);
  if (!NT_SUCCESS (Status)) { goto Exit; }
  BusIf = (UCHAR)((BusIf & ~SDIO_BUS_WIDTH_MASK) | SDIO_BUS_WIDTH_4BIT);
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_BUS_IF, &BusIf, NULL);
  if (!NT_SUCCESS (Status)) { goto Exit; }
  DwSdioSetBusWidth (&Ctx->Sdio, 4u);

  Status = SdioSetFbrBlockSize (&Ctx->Sdio, 1u, 64u);
  if (NT_SUCCESS (Status)) { Status = SdioSetFbrBlockSize (&Ctx->Sdio, 2u, 512u); }
  if (!NT_SUCCESS (Status)) { goto Exit; }

  Status = DwSdioSetClock (&Ctx->Sdio, 25000000u);
  if (NT_SUCCESS (Status)) { Status = TestBusSpeedCanary (Ctx, Cores.Cr4Base, 25000000u); }
  if (!NT_SUCCESS (Status)) {
    Status = DwSdioSetClock (&Ctx->Sdio, 12500000u);
    if (NT_SUCCESS (Status)) { Status = TestBusSpeedCanary (Ctx, Cores.Cr4Base, 12500000u); }
    if (!NT_SUCCESS (Status)) { goto Exit; }
  }

  Status = ChipDisableCore (Ctx, Cores.D11Wrap, 0u, 0u);
  if (NT_SUCCESS (Status)) {
    Status = ChipResetCore (Ctx, Cores.Cr4Wrap, ARMCR4_BCMA_IOCTL_CPUHALT, ARMCR4_BCMA_IOCTL_CPUHALT, ARMCR4_BCMA_IOCTL_CPUHALT);
  }
  if (!NT_SUCCESS (Status)) { goto Exit; }

  Status = BackplaneTransferDma (Ctx, TRUE, RamBase, FwBuf, FwLen, &FailAddr);
  if (!NT_SUCCESS (Status)) { LogSdioError (Ctx, "FW DMA", TRUE, FailAddr, Status); goto Exit; }
  Status = BackplaneTransferDma (Ctx, FALSE, RamBase, VerifyBuf, sizeof (VerifyBuf), &FailAddr);
  if (!NT_SUCCESS (Status) || (RtlCompareMemory (FwBuf, VerifyBuf, sizeof (VerifyBuf)) != sizeof (VerifyBuf))) {
    Status = STATUS_DATA_ERROR;
    goto Exit;
  }

  Status = BackplaneTransferDma (Ctx, TRUE, RamBase + RamSize - NvImgLen, NvImg, NvImgLen, &FailAddr);
  if (NT_SUCCESS (Status)) {
    Status = BackplaneRead32 (Ctx, RamBase + RamSize - 4u, &ReadBackToken);
  }
  if (!NT_SUCCESS (Status) || (ReadBackToken != NvToken)) {
    if (NT_SUCCESS (Status)) { Status = STATUS_DATA_ERROR; }
    goto Exit;
  }

  RstVec = (ULONG)FwBuf[0] | ((ULONG)FwBuf[1] << 8) | ((ULONG)FwBuf[2] << 16) | ((ULONG)FwBuf[3] << 24);
  Status = BackplaneWrite32 (Ctx, Cores.SdioBase + SDIO_REG_INTSTATUS, 0xFFFFFFFFu);
  if (NT_SUCCESS (Status) && (RstVec != 0u)) {
    Status = BackplaneWrite32 (Ctx, 0x00000000u, RstVec);
  }
  if (NT_SUCCESS (Status)) {
    Status = ChipResetCore (Ctx, Cores.Cr4Wrap, ARMCR4_BCMA_IOCTL_CPUHALT, 0u, 0u);
  }
  if (!NT_SUCCESS (Status)) { goto Exit; }

  for (Tries = 0; Tries < 40u; Tries++) {
    ULONG Tail = 0;
    if (NT_SUCCESS (BackplaneRead32 (Ctx, RamBase + RamSize - 4u, &Tail)) &&
        (Tail != NvToken) && (Tail >= RamBase) && (Tail < (RamBase + RamSize - sizeof (Shared)))) {
      ShAddr = Tail;
      break;
    }
    SleepMs (25);
  }

  IoEx = SDIO_FUNC1_MASK | SDIO_FUNC2_MASK;
  Status = DwSdioCmd52 (&Ctx->Sdio, TRUE, 0u, SDIO_CCCR_IOEx, &IoEx, NULL);
  if (!NT_SUCCESS (Status)) { goto Exit; }
  for (Tries = 0; Tries < 300u; Tries++) {
    Status = DwSdioCmd52 (&Ctx->Sdio, FALSE, 0u, SDIO_CCCR_IORx, &IoRx, NULL);
    if (NT_SUCCESS (Status) && ((IoRx & SDIO_FUNC2_MASK) != 0u)) { break; }
    SleepMs (10);
  }
  if ((IoRx & SDIO_FUNC2_MASK) == 0u) {
    Status = STATUS_IO_TIMEOUT;
    goto Exit;
  }

  Ctx->SdioCoreBase = Cores.SdioBase;
  Ctx->TxSeq        = 0u;
  Ctx->TxMax        = 2u;
  Ctx->DcmdReqId    = 0u;
  (void)BackplaneWrite32 (Ctx, Ctx->SdioCoreBase + SDIO_REG_HOSTINTMASK, I_HMB_SW_MASK);
  (void)PollAndAckSdioInt (Ctx);

  for (Tries = 0; Tries < 8u; Tries++) {
    UCHAR Chan = 0, Doff = 0;
    ULONG Len = 0;
    if (!NT_SUCCESS (SdpcmRxOneFrame (Ctx, Ctx->RxBuf, HW_RX_BUF_BYTES, &Chan, &Doff, &Len))) {
      break;
    }
  }

  Status = BcdcIoctl (Ctx, BRCMF_C_GET_VERSION, FALSE, &WlcVer, sizeof (WlcVer), &FwSt);
  if (!NT_SUCCESS (Status)) { goto Exit; }
  if (Ctx->HasOverrideMac) {
    Status = BcdcIovarSet (Ctx, "cur_etheraddr", Ctx->OverrideMac, sizeof (Ctx->OverrideMac), &FwSt);
    OsLog ("bcmwifi: cur_etheraddr override -> st=0x%08lx fw=%ld", Status, FwSt);
  }
  Status = BcdcIovarGet (Ctx, "cur_etheraddr", Ctx->MacAddr, sizeof (Ctx->MacAddr), &FwSt);
  if (!NT_SUCCESS (Status)) { goto Exit; }

  ValU32 = 0u;
  (void)BcdcIovarSet (Ctx, "bus:rxglom", &ValU32, sizeof (ValU32), &FwSt);
  (void)BcdcIovarSet (Ctx, "mpc", &ValU32, sizeof (ValU32), &FwSt);
  (void)BcdcIoctl (Ctx, BRCMF_C_SET_PM, TRUE, &ValU32, sizeof (ValU32), &FwSt);
  ValU32 = 1u;
  (void)BcdcIoctl (Ctx, BRCMF_C_SET_INFRA, TRUE, &ValU32, sizeof (ValU32), &FwSt);

  RtlZeroMemory (&Country, sizeof (Country));
  RtlCopyMemory (Country.CountryAbbrev, "FR", 2u);
  RtlCopyMemory (Country.Ccode, "FR", 2u);
  Country.Rev = -1;
  if (!NT_SUCCESS (BcdcIovarSet (Ctx, "country", &Country, sizeof (Country), &FwSt))) {
    Country.Rev = 0;
    (void)BcdcIovarSet (Ctx, "country", &Country, sizeof (Country), &FwSt);
  }

  Status = BcdcIoctl (Ctx, BRCMF_C_UP, TRUE, NULL, 0u, &FwSt);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: WLC_UP failed st=0x%08lx fw=%ld", Status, FwSt);
    goto Exit;
  }

  RtlZeroMemory (EventMask, sizeof (EventMask));
  (void)BcdcIovarGet (Ctx, "event_msgs", EventMask, sizeof (EventMask), &FwSt);
  EventMask[BRCMF_E_SET_SSID / 8u]     |= (UCHAR)(1u << (BRCMF_E_SET_SSID % 8u));
  EventMask[BRCMF_E_AUTH / 8u]         |= (UCHAR)(1u << (BRCMF_E_AUTH % 8u));
  EventMask[BRCMF_E_DEAUTH / 8u]       |= (UCHAR)(1u << (BRCMF_E_DEAUTH % 8u));
  EventMask[BRCMF_E_DEAUTH_IND / 8u]   |= (UCHAR)(1u << (BRCMF_E_DEAUTH_IND % 8u));
  EventMask[BRCMF_E_ASSOC / 8u]        |= (UCHAR)(1u << (BRCMF_E_ASSOC % 8u));
  EventMask[BRCMF_E_DISASSOC / 8u]     |= (UCHAR)(1u << (BRCMF_E_DISASSOC % 8u));
  EventMask[BRCMF_E_DISASSOC_IND / 8u] |= (UCHAR)(1u << (BRCMF_E_DISASSOC_IND % 8u));
  EventMask[BRCMF_E_LINK / 8u]          |= (UCHAR)(1u << (BRCMF_E_LINK % 8u));
  EventMask[BRCMF_E_ROAM / 8u]          |= (UCHAR)(1u << (BRCMF_E_ROAM % 8u));
  EventMask[BRCMF_E_PSK_SUP / 8u]       |= (UCHAR)(1u << (BRCMF_E_PSK_SUP % 8u));
  EventMask[BRCMF_E_SCAN_COMPLETE / 8u] |= (UCHAR)(1u << (BRCMF_E_SCAN_COMPLETE % 8u));
  EventMask[BRCMF_E_ESCAN_RESULT / 8u]  |= (UCHAR)(1u << (BRCMF_E_ESCAN_RESULT % 8u));
  EventMask[BRCMF_E_ASSOC_REQ_IE / 8u]  |= (UCHAR)(1u << (BRCMF_E_ASSOC_REQ_IE % 8u));
  EventMask[BRCMF_E_ASSOC_RESP_IE / 8u] |= (UCHAR)(1u << (BRCMF_E_ASSOC_RESP_IE % 8u));
  (void)BcdcIovarSet (Ctx, "event_msgs", EventMask, sizeof (EventMask), &FwSt);

  OsLog ("bcmwifi: J4 HW ready (WLC=%lu sh=0x%lx MAC=%02x:%02x:%02x:%02x:%02x:%02x)",
         WlcVer, ShAddr,
         Ctx->MacAddr[0], Ctx->MacAddr[1], Ctx->MacAddr[2],
         Ctx->MacAddr[3], Ctx->MacAddr[4], Ctx->MacAddr[5]);
  Status = STATUS_SUCCESS;

Exit:
  if (NvImg != NULL) { ExFreePoolWithTag (NvImg, BCMWIFI_POOL_TAG); }
  if (NvRaw != NULL) { ExFreePoolWithTag (NvRaw, BCMWIFI_POOL_TAG); }
  if (FwBuf != NULL) { ExFreePoolWithTag (FwBuf, BCMWIFI_POOL_TAG); }
  return Status;
}

//
// ---------------------------------------------------------------------------
// API publique BcmHw*
// ---------------------------------------------------------------------------
//

static PUCHAR
MapFixedIo (ULONG PhysAddr, ULONG Size)
{
  PHYSICAL_ADDRESS Pa;
  Pa.QuadPart = PhysAddr;
  return (PUCHAR)MmMapIoSpace (Pa, Size, MmNonCached);
}

NTSTATUS
BcmHwCreateAndStart (
  PHYSICAL_ADDRESS        DwmciPhys,
  ULONG                   DwmciSize,
  const UCHAR             *OverrideMac,
  PVOID                   MiniportCtx,
  const BCM_HW_CALLBACKS  *Callbacks,
  PBCM_HW_CTX             *OutHw,
  UCHAR                   OutMac[6]
  )
{
  PBCM_HW_CTX Ctx;
  NTSTATUS    Status;

  *OutHw = NULL;
  Ctx = (PBCM_HW_CTX)ExAllocatePoolWithTag (NonPagedPool, sizeof (BCM_HW_CTX), BCMWIFI_POOL_TAG);
  if (Ctx == NULL) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory (Ctx, sizeof (*Ctx));
  Ctx->MiniportCtx = MiniportCtx;
  if (Callbacks != NULL) {
    Ctx->Callbacks = *Callbacks;
  }
  if (OverrideMac != NULL) {
    Ctx->HasOverrideMac = TRUE;
    RtlCopyMemory (Ctx->OverrideMac, OverrideMac, 6u);
  }

  Ctx->TxBuf    = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, HW_TX_BUF_BYTES, BCMWIFI_POOL_TAG);
  Ctx->RxBuf    = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, HW_RX_BUF_BYTES, BCMWIFI_POOL_TAG);
  Ctx->BssCache = (BCM_BSS_ENTRY *)ExAllocatePoolWithTag (NonPagedPool,
                                                          BCM_BSS_MAX_ENTRIES * sizeof (BCM_BSS_ENTRY),
                                                          BCMWIFI_POOL_TAG);
  KeInitializeSpinLock (&Ctx->BssLock);
  if ((Ctx->TxBuf == NULL) || (Ctx->RxBuf == NULL) || (Ctx->BssCache == NULL)) {
    BcmHwDestroy (Ctx);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory (Ctx->BssCache, BCM_BSS_MAX_ENTRIES * sizeof (BCM_BSS_ENTRY));

  Ctx->DwmciSize = (DwmciSize >= DWMCI1_DEFAULT_SIZE) ? DwmciSize : DWMCI1_DEFAULT_SIZE;
  Ctx->DwmciBase = (PUCHAR)MmMapIoSpace (DwmciPhys, Ctx->DwmciSize, MmNonCached);
  if (Ctx->DwmciSize >= 0x2000u) {
    Ctx->DwmciSmuBase   = (Ctx->DwmciBase != NULL) ? (Ctx->DwmciBase + 0x1000u) : NULL;
    Ctx->DwmciSmuMapped = FALSE;
  } else {
    Ctx->DwmciSmuBase   = MapFixedIo (DWMCI1_SMU_PHYS, DWMCI1_SMU_SIZE);
    Ctx->DwmciSmuMapped = (Ctx->DwmciSmuBase != NULL);
  }
  Ctx->CmuBase    = MapFixedIo (CMU_FSYS_PHYS, CMU_FSYS_SIZE);
  Ctx->GpioRtBase = MapFixedIo (GPIO_RT_PHYS, GPIO_RT_SIZE);
  Ctx->GpioTBase  = MapFixedIo (GPIO_T_PHYS, GPIO_T_SIZE);
  Ctx->GpioBBase  = MapFixedIo (GPIO_B_PHYS, GPIO_B_SIZE);
  Ctx->HsI2c3Base = MapFixedIo (HSI2C3_PHYS, HSI2C3_SIZE);

  if ((Ctx->DwmciBase == NULL) || (Ctx->CmuBase == NULL) || (Ctx->GpioRtBase == NULL) ||
      (Ctx->GpioTBase == NULL) || (Ctx->GpioBBase == NULL) || (Ctx->HsI2c3Base == NULL)) {
    BcmHwDestroy (Ctx);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  Status = BringUpChipAndFirmware (Ctx);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: BringUpChipAndFirmware failed st=0x%08lx", Status);
    BcmHwDestroy (Ctx);
    return Status;
  }

  RtlCopyMemory (OutMac, Ctx->MacAddr, 6u);
  *OutHw = Ctx;
  return STATUS_SUCCESS;
}

VOID
BcmHwDestroy (PBCM_HW_CTX Ctx)
{
  if (Ctx == NULL) {
    return;
  }
  if (Ctx->SdioInited) {
    DwSdioCleanup (&Ctx->Sdio);
    Ctx->SdioInited = FALSE;
  }
  if ((Ctx->GpioTBase != NULL) && (Ctx->GpioRtBase != NULL)) {
    SdioPinsConfig (Ctx, FALSE);
    WlanPowerSet (Ctx, FALSE);
  }
  if (Ctx->DwmciSmuMapped && (Ctx->DwmciSmuBase != NULL)) {
    MmUnmapIoSpace (Ctx->DwmciSmuBase, DWMCI1_SMU_SIZE);
  }
  if (Ctx->DwmciBase != NULL)  { MmUnmapIoSpace (Ctx->DwmciBase, Ctx->DwmciSize); }
  if (Ctx->CmuBase != NULL)    { MmUnmapIoSpace (Ctx->CmuBase, CMU_FSYS_SIZE); }
  if (Ctx->GpioRtBase != NULL) { MmUnmapIoSpace (Ctx->GpioRtBase, GPIO_RT_SIZE); }
  if (Ctx->GpioTBase != NULL)  { MmUnmapIoSpace (Ctx->GpioTBase, GPIO_T_SIZE); }
  if (Ctx->GpioBBase != NULL)  { MmUnmapIoSpace (Ctx->GpioBBase, GPIO_B_SIZE); }
  if (Ctx->HsI2c3Base != NULL) { MmUnmapIoSpace (Ctx->HsI2c3Base, HSI2C3_SIZE); }
  if (Ctx->TxBuf != NULL)      { ExFreePoolWithTag (Ctx->TxBuf, BCMWIFI_POOL_TAG); }
  if (Ctx->RxBuf != NULL)      { ExFreePoolWithTag (Ctx->RxBuf, BCMWIFI_POOL_TAG); }
  if (Ctx->BssCache != NULL)   { ExFreePoolWithTag (Ctx->BssCache, BCMWIFI_POOL_TAG); }
  Wpa2ClearContext (&Ctx->Wpa2);
  HwSecureZero (Ctx, sizeof (*Ctx));
  ExFreePoolWithTag (Ctx, BCMWIFI_POOL_TAG);
}

static VOID
QueryAssocReqRsnIe (PBCM_HW_CTX Ctx)
{
  BCMF_ASSOC_INFO_HDR Info;
  LONG                FwSt = 0;
  ULONG               FixedHdr, IeLen;
  UCHAR               IeBuf[384];
  UCHAR               RsnBuf[WPA2_MAX_RSN_IE_LEN];
  ULONG               RsnLen = 0u;

  RtlZeroMemory (&Info, sizeof (Info));
  if (!NT_SUCCESS (BcdcIovarGet (Ctx, "assoc_info", &Info, sizeof (Info), &FwSt)) || (FwSt < 0)) {
    return;
  }
  FixedHdr = 4u + (((Info.Flags & WLC_ASSOC_REQ_IS_REASSOC) != 0u) ? 6u : 0u);
  if (Info.ReqLen <= FixedHdr) {
    return;
  }
  IeLen = Info.ReqLen - FixedHdr;
  if (IeLen > sizeof (IeBuf)) {
    IeLen = sizeof (IeBuf);
  }
  RtlZeroMemory (IeBuf, IeLen);
  if (NT_SUCCESS (BcdcIovarGet (Ctx, "assoc_req_ies", IeBuf, IeLen, &FwSt)) && (FwSt >= 0)) {
    if (Wpa2FindRsnIeInTlvs (IeBuf, IeLen, RsnBuf, sizeof (RsnBuf), &RsnLen)) {
      Wpa2UpdateRsnIe (&Ctx->Wpa2, RsnBuf, RsnLen);
      Ctx->AssocReqIeCaptured = TRUE;
      OsLog ("bcmwifi: AssocReq RSN IE len=%lu", RsnLen);
    }
  }
}

static NTSTATUS
BcmHwInstallKey (
  PBCM_HW_CTX  Ctx,
  ULONG        Index,
  ULONG        Algo,
  ULONG        Flags,
  const UCHAR  *KeyBytes,
  ULONG        KeyLen,
  const UCHAR  *EaOpt,
  const UCHAR  *RxIv6Opt
  )
{
  BCMF_WSEC_KEY Key;
  LONG          FwSt = 0;
  NTSTATUS      Status;

  if ((KeyBytes == NULL) || (KeyLen == 0u) || (KeyLen > DOT11_MAX_KEY_SIZE)) {
    return STATUS_INVALID_PARAMETER;
  }

  RtlZeroMemory (&Key, sizeof (Key));
  Key.Index = Index;
  Key.Len   = KeyLen;
  Key.Algo  = Algo;
  Key.Flags = Flags;
  RtlCopyMemory (Key.Data, KeyBytes, KeyLen);

  // bcmdhd/wl_cfg80211.c (WL_MODE_BSS) : permutation MIC TX/RX [16..23] <-> [24..31] pour TKIP
  if ((Algo == CRYPTO_ALGO_TKIP) && (KeyLen == 32u)) {
    UCHAR Tmp[8];
    RtlCopyMemory (Tmp, Key.Data + 24u, 8u);
    RtlCopyMemory (Key.Data + 24u, Key.Data + 16u, 8u);
    RtlCopyMemory (Key.Data + 16u, Tmp, 8u);
    HwSecureZero (Tmp, sizeof (Tmp));
  }

  if (EaOpt != NULL) {
    RtlCopyMemory (Key.Ea, EaOpt, 6u);
  }
  if (RxIv6Opt != NULL) {
    Key.RxIv.Hi = ((ULONG)RxIv6Opt[5] << 24) |
                  ((ULONG)RxIv6Opt[4] << 16) |
                  ((ULONG)RxIv6Opt[3] << 8)  |
                  (ULONG)RxIv6Opt[2];
    Key.RxIv.Lo = (USHORT)(((USHORT)RxIv6Opt[1] << 8) | (USHORT)RxIv6Opt[0]);
    Key.IvInitialized = 1;
  }

  Status = BcdcIovarSet (Ctx, "wsec_key", &Key, sizeof (Key), &FwSt);
  if (!NT_SUCCESS (Status) || (FwSt < 0)) {
    Status = BcdcIoctl (Ctx, BRCMF_C_SET_KEY, TRUE, &Key, sizeof (Key), &FwSt);
  }
  HwSecureZero (&Key, sizeof (Key));

  OsLog ("bcmwifi: key install idx=%lu algo=%lu len=%lu st=0x%08lx fw=%ld",
         Index, Algo, KeyLen, Status, FwSt);
  return (NT_SUCCESS (Status) && (FwSt >= 0)) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static VOID
ProcessOneEapolFrame (PBCM_HW_CTX Ctx, const UCHAR *EthFrame, ULONG EthLen)
{
  BCM_WPA2_ACTION Act;
  NTSTATUS        TxSt, KeySt;
  BOOLEAN         PtkOk = TRUE, GtkOk = TRUE;

  if (!Ctx->UsePsk) {
    return;
  }
  if (!Ctx->AssocReqIeCaptured) {
    QueryAssocReqRsnIe (Ctx);
  }

  Wpa2ProcessEapolRx (&Ctx->Wpa2, EthFrame, EthLen, KeQueryInterruptTime (), &Act);
  if (Act.Error) {
    OsLog ("bcmwifi: WPA2 EAPOL verify/unwrap failed");
    HwSecureZero (&Act, sizeof (Act));
    return;
  }
  if (!Act.Handled) {
    return;
  }

  if (Act.HasTxFrame) {
    TxSt = BcmHwTxEthFrame (Ctx, Act.TxFrame, Act.TxLen);
    OsLog ("bcmwifi: WPA2 EAPOL TX len=%lu st=0x%08lx", Act.TxLen, TxSt);
  }

  if (Act.InstallPtk || Act.InstallGtk) {
    // dhd_linux.c:3229 — garantir que M4/G2 sorte avant l'activation du chiffrement materiel.
    SleepMs (25);

    if (Act.InstallPtk) {
      KeySt = BcmHwInstallKey (Ctx, 0u, CRYPTO_ALGO_AES_CCM, 0u,
                               Act.Tk, WPA2_TK_LEN, Act.Bssid, NULL);
      PtkOk = NT_SUCCESS (KeySt);
    }
    if (Act.InstallGtk) {
      ULONG GtkAlgo = (Act.GtkLen == 32u) ? CRYPTO_ALGO_TKIP : CRYPTO_ALGO_AES_CCM;
      KeySt = BcmHwInstallKey (Ctx, Act.GtkKeyId, GtkAlgo, WL_PRIMARY_KEY,
                               Act.Gtk, Act.GtkLen, NULL, Act.GtkRsc);
      GtkOk = NT_SUCCESS (KeySt);
    }

    if (Act.HandshakeComplete && PtkOk && GtkOk) {
      Ctx->SupKeyed = TRUE;
      RtlCopyMemory (Ctx->Bssid, Act.Bssid, 6u);
      IndicateLinkChange (Ctx, TRUE);
    }
  }

  HwSecureZero (&Act, sizeof (Act));
}

NTSTATUS
BcmHwConnect (
  PBCM_HW_CTX  Ctx,
  const CHAR   *Ssid,
  ULONG        SsidLen,
  const CHAR   *Psk,
  ULONG        PskLen,
  BOOLEAN      AllowTkipGroup
  )
{
  NTSTATUS       Status;
  LONG           FwSt = 0;
  ULONG          ValU32;
  ULONG          Wsec;
  ULONG          WpaAuth;
  UCHAR          DefaultRsn[WPA2_DEFAULT_RSN_LEN];
  BOOLEAN        WasCached = FALSE;
  BCMF_SSID_LE   SsidLe;

  if ((Ctx == NULL) || (Ssid == NULL) || (SsidLen == 0u) || (SsidLen > 32u)) {
    return STATUS_INVALID_PARAMETER;
  }
  if (PskLen > WSEC_MAX_PSK_LEN) {
    return STATUS_INVALID_PARAMETER;
  }

  Ctx->AllowTkipGroup      = AllowTkipGroup;
  Ctx->RawLinkUp           = FALSE;
  Ctx->SupKeyed            = FALSE;
  Ctx->NeedTkipRetry       = FALSE;
  Ctx->AssocReqIeCaptured  = FALSE;
  Ctx->PendingAssocIeQuery = FALSE;
  Ctx->PendingIndicateUp   = FALSE;
  Ctx->PendingIndicateDown = FALSE;
  Ctx->EapolQHead          = 0u;
  Ctx->EapolQTail          = 0u;
  Ctx->EapolQCount         = 0u;
  Ctx->TargetSsidLen       = SsidLen;
  RtlZeroMemory (Ctx->TargetSsid, sizeof (Ctx->TargetSsid));
  RtlCopyMemory (Ctx->TargetSsid, Ssid, SsidLen);

  // 1. Authentification 802.11 Open System (WPA2 utilise Open auth + 4-way handshake)
  ValU32 = 0u;
  (void)BcdcIoctl (Ctx, BRCMF_C_SET_AUTH, TRUE, &ValU32, sizeof (ValU32), &FwSt);

  // Desactiver supplicant interne puce (renvoie -23 si absent du firmware : ignore)
  (void)BcdcIovarSet (Ctx, "sup_wpa", &ValU32, sizeof (ValU32), &FwSt);

  if (PskLen > 0u) {
    if (Psk == NULL || PskLen < WSEC_MIN_PSK_LEN) {
      OsLog ("bcmwifi: invalid PSK len %lu (expected %u..%u)", PskLen, WSEC_MIN_PSK_LEN, WSEC_MAX_PSK_LEN);
      return STATUS_INVALID_PARAMETER;
    }
    if (!Wpa2SetCredentials (&Ctx->Wpa2, Ssid, SsidLen, Psk, PskLen, &WasCached)) {
      return STATUS_INVALID_PARAMETER;
    }
    OsLog ("bcmwifi: WPA2 PMK ready (cached=%u)", WasCached ? 1u : 0u);

    Ctx->UsePsk = TRUE;
    Wsec        = AllowTkipGroup ? (AES_ENABLED | TKIP_ENABLED) : AES_ENABLED;
    WpaAuth     = WPA2_AUTH_PSK;

    Status = BcdcIoctl (Ctx, BRCMF_C_SET_WSEC, TRUE, &Wsec, sizeof (Wsec), &FwSt);
    if (!NT_SUCCESS (Status)) {
      OsLog ("bcmwifi: WLC_SET_WSEC(0x%lx) failed st=0x%08lx fw=%ld", Wsec, Status, FwSt);
      return Status;
    }

    Status = BcdcIoctl (Ctx, BRCMF_C_SET_WPA_AUTH, TRUE, &WpaAuth, sizeof (WpaAuth), &FwSt);
    if (!NT_SUCCESS (Status)) {
      OsLog ("bcmwifi: WLC_SET_WPA_AUTH(0x%lx) failed st=0x%08lx fw=%ld", WpaAuth, Status, FwSt);
      return Status;
    }

    Wpa2BuildDefaultRsnIe (AllowTkipGroup, DefaultRsn);
    Wpa2ResetSession (&Ctx->Wpa2, Ctx->MacAddr, DefaultRsn, sizeof (DefaultRsn));
    (void)BcdcIovarSet (Ctx, "wpaie", DefaultRsn, sizeof (DefaultRsn), &FwSt);
  } else {
    Ctx->UsePsk = FALSE;
    Wpa2ResetSession (&Ctx->Wpa2, Ctx->MacAddr, NULL, 0u);
    (void)BcdcIovarSet (Ctx, "wpaie", NULL, 0u, &FwSt);
    ValU32 = 0u;
    (void)BcdcIoctl (Ctx, BRCMF_C_SET_WSEC, TRUE, &ValU32, sizeof (ValU32), &FwSt);
    ValU32 = WPA_AUTH_DISABLED;
    (void)BcdcIoctl (Ctx, BRCMF_C_SET_WPA_AUTH, TRUE, &ValU32, sizeof (ValU32), &FwSt);
  }

  OsLog ("bcmwifi: J4 assoc ssid=\"%s\" mode=%s (psk_len=%lu)",
         Ctx->TargetSsid,
         Ctx->UsePsk ? (AllowTkipGroup ? "WPA2-PSK(AES+TKIP)" : "WPA2-PSK(AES)") : "OPEN",
         PskLen);

  RtlZeroMemory (&SsidLe, sizeof (SsidLe));
  SsidLe.SsidLen = SsidLen;
  RtlCopyMemory (SsidLe.Ssid, Ssid, SsidLen);
  Status = BcdcIoctl (Ctx, BRCMF_C_SET_SSID, TRUE, &SsidLe, sizeof (SsidLe), &FwSt);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: WLC_SET_SSID failed st=0x%08lx fw=%ld", Status, FwSt);
  }
  return Status;
}

NTSTATUS
BcmHwDisconnect (PBCM_HW_CTX Ctx)
{
  LONG FwSt = 0;
  if (Ctx == NULL) { return STATUS_INVALID_PARAMETER; }
  Ctx->RawLinkUp           = FALSE;
  Ctx->SupKeyed            = FALSE;
  Ctx->PendingIndicateUp   = FALSE;
  Ctx->PendingIndicateDown = FALSE;
  Wpa2ResetSession (&Ctx->Wpa2, Ctx->MacAddr, NULL, 0u);
  IndicateLinkChange (Ctx, FALSE);
  return BcdcIoctl (Ctx, BRCMF_C_DISASSOC, TRUE, NULL, 0u, &FwSt);
}

NTSTATUS
BcmHwTxEthFrame (PBCM_HW_CTX Ctx, const UCHAR *EthFrame, ULONG EthLen)
{
  ULONG            HwLen, TransferLen;
  BCMF_BCDC_HEADER *Bcdc;
  NTSTATUS         Status;

  if ((Ctx == NULL) || (EthFrame == NULL) || (EthLen < 14u)) {
    return STATUS_INVALID_PARAMETER;
  }
  HwLen       = SDPCM_HDRLEN + sizeof (BCMF_BCDC_HEADER) + EthLen;
  TransferLen = (HwLen + 3u) & ~3u;
  if (TransferLen > HW_TX_BUF_BYTES) {
    return STATUS_BUFFER_OVERFLOW;
  }

  SdpcmWaitTxCredits (Ctx, TRUE);

  // Effacer uniquement les en-tetes et les octets de remplissage en fin de trame.
  RtlZeroMemory (Ctx->TxBuf, SDPCM_HDRLEN + sizeof (BCMF_BCDC_HEADER));
  if (TransferLen > HwLen) {
    RtlZeroMemory (Ctx->TxBuf + HwLen, TransferLen - HwLen);
  }

  Ctx->TxBuf[0]  = (UCHAR)(HwLen & 0xFFu);
  Ctx->TxBuf[1]  = (UCHAR)((HwLen >> 8) & 0xFFu);
  Ctx->TxBuf[2]  = (UCHAR)((~HwLen) & 0xFFu);
  Ctx->TxBuf[3]  = (UCHAR)(((~HwLen) >> 8) & 0xFFu);
  Ctx->TxBuf[4]  = Ctx->TxSeq++;
  Ctx->TxBuf[5]  = SDPCM_DATA_CHANNEL;
  Ctx->TxBuf[6]  = 0u;
  Ctx->TxBuf[7]  = SDPCM_HDRLEN;

  Bcdc             = (BCMF_BCDC_HEADER *)(Ctx->TxBuf + SDPCM_HDRLEN);
  Bcdc->Flags      = (UCHAR)(BCDC_PROTO_VER << BCDC_FLAG_VER_SHIFT);
  Bcdc->Priority   = 0u;
  Bcdc->Flags2     = 0u;
  Bcdc->DataOffset = 0u;

  RtlCopyMemory (Ctx->TxBuf + SDPCM_HDRLEN + sizeof (BCMF_BCDC_HEADER), EthFrame, EthLen);

  Status = F2TransferDma (Ctx, TRUE, Ctx->TxBuf, TransferLen);
  if (NT_SUCCESS (Status)) {
    if (Ctx->TxDataLogCount < 5u) {
      Ctx->TxDataLogCount++;
      OsLog ("bcmwifi: TX 802.3 #%lu len=%lu type=%02x%02x",
             Ctx->TxDataLogCount, EthLen, EthFrame[12], EthFrame[13]);
    }
  } else {
    LogSdioError (Ctx, "DATA TX", TRUE, HwLen, Status);
  }
  return Status;
}

VOID
BcmHwDrainNativeEvents (PBCM_HW_CTX Ctx)
{
  if ((Ctx == NULL) || !Ctx->NativeMode) {
    return;
  }
  while (Ctx->NativeEvCount > 0u) {
    BCM_HW_NATIVE_EVENT Ev = Ctx->NativeEvQ[Ctx->NativeEvHead];
    Ctx->NativeEvHead = (Ctx->NativeEvHead + 1u) % RTL_NUMBER_OF (Ctx->NativeEvQ);
    Ctx->NativeEvCount--;
    if (Ctx->Callbacks.OnNativeEvent != NULL) {
      Ctx->Callbacks.OnNativeEvent (Ctx->MiniportCtx, &Ev);
    }
  }
}

ULONG
BcmHwPollRx (PBCM_HW_CTX Ctx, ULONG MaxFrames)
{
  ULONG Count = 0;

  if (Ctx == NULL) {
    return 0u;
  }

  (void)PollAndAckSdioInt (Ctx);
  while (Count < MaxFrames) {
    UCHAR    Chan = 0, Doff = 0;
    ULONG    FrameLen = 0;
    NTSTATUS Status = SdpcmRxOneFrame (Ctx, Ctx->RxBuf, HW_RX_BUF_BYTES, &Chan, &Doff, &FrameLen);
    if (Status == STATUS_NO_MORE_ENTRIES) {
      break;
    }
    if (!NT_SUCCESS (Status)) {
      break;
    }
    DispatchRxFrame (Ctx, Ctx->RxBuf, Chan, Doff, FrameLen);
    if (Ctx->NativeMode) {
      // Drainer AssocOk/Disassoc AVANT la lecture d'une trame EAPOL suivante dans la meme rafale SDIO.
      BcmHwDrainNativeEvents (Ctx);
    }
    Count++;
  }

  if (Ctx->NativeMode) {
    BcmHwDrainNativeEvents (Ctx);
  } else {
    if (Ctx->PendingIndicateDown) {
      Ctx->PendingIndicateDown = FALSE;
      IndicateLinkChange (Ctx, FALSE);
    }

    if (Ctx->PendingAssocIeQuery) {
      Ctx->PendingAssocIeQuery = FALSE;
      if (Ctx->UsePsk && !Ctx->AssocReqIeCaptured) {
        QueryAssocReqRsnIe (Ctx);
      }
    }

    while (Ctx->EapolQCount > 0u) {
      UCHAR Frame[512];
      ULONG Len = Ctx->EapolQLen[Ctx->EapolQHead];
      RtlCopyMemory (Frame, Ctx->EapolQ[Ctx->EapolQHead], Len);
      Ctx->EapolQHead = (Ctx->EapolQHead + 1u) % RTL_NUMBER_OF (Ctx->EapolQ);
      Ctx->EapolQCount--;
      ProcessOneEapolFrame (Ctx, Frame, Len);
    }

    if (Ctx->PendingIndicateUp) {
      Ctx->PendingIndicateUp = FALSE;
      if (Ctx->RawLinkUp && (!Ctx->UsePsk || Ctx->SupKeyed)) {
        IndicateLinkChange (Ctx, TRUE);
      }
    }
  }

  if (Ctx->ScanInProgress && ((QueryTimeMs () - Ctx->ScanStartMs) >= 4000ULL)) {
    Ctx->ScanInProgress       = FALSE;
    Ctx->ScanPendingStatus    = STATUS_SUCCESS;
    Ctx->ScanCompletedPending = TRUE;
  }

  if (Ctx->ScanCompletedPending) {
    NTSTATUS ScanSt = Ctx->ScanPendingStatus;
    ULONG    Aps;
    KIRQL    Irql;

    Ctx->ScanCompletedPending = FALSE;
    KeAcquireSpinLock (&Ctx->BssLock, &Irql);
    Aps = Ctx->BssCount;
    KeReleaseSpinLock (&Ctx->BssLock, Irql);

    OsLog ("bcmwifi: J5a scan complete (%lu APs)", Aps);
    if (Ctx->Callbacks.OnScanComplete != NULL) {
      Ctx->Callbacks.OnScanComplete (Ctx->MiniportCtx, ScanSt);
    }
  }

  return Count;
}

VOID
BcmHwFlushBssList (PBCM_HW_CTX Ctx)
{
  KIRQL Irql;
  if (Ctx == NULL) {
    return;
  }
  KeAcquireSpinLock (&Ctx->BssLock, &Irql);
  Ctx->BssCount = 0u;
  KeReleaseSpinLock (&Ctx->BssLock, Irql);
}

ULONG
BcmHwSnapshotBssList (PBCM_HW_CTX Ctx, BCM_BSS_ENTRY *OutEntries, ULONG MaxEntries)
{
  KIRQL Irql;
  ULONG CopyCount;

  if ((Ctx == NULL) || (Ctx->BssCache == NULL) || (OutEntries == NULL) || (MaxEntries == 0u)) {
    return 0u;
  }
  KeAcquireSpinLock (&Ctx->BssLock, &Irql);
  CopyCount = (Ctx->BssCount <= MaxEntries) ? Ctx->BssCount : MaxEntries;
  if (CopyCount > 0u) {
    RtlCopyMemory (OutEntries, Ctx->BssCache, CopyCount * sizeof (BCM_BSS_ENTRY));
  }
  KeReleaseSpinLock (&Ctx->BssLock, Irql);
  return CopyCount;
}

NTSTATUS
BcmHwStartScan (PBCM_HW_CTX Ctx, const UCHAR *OptSsid, ULONG OptSsidLen)
{
  BCMF_ESCAN_PARAMS_LE Params;
  LONG                 FwSt = 0;
  NTSTATUS             Status;

  if (Ctx == NULL) {
    return STATUS_INVALID_PARAMETER;
  }

  RtlZeroMemory (&Params, sizeof (Params));
  Params.Version = WL_ESCAN_REQ_VERSION;
  Params.Action  = WL_ESCAN_ACTION_START;
  Params.SyncId  = ++Ctx->ScanSyncId;
  if (Params.SyncId == 0u) {
    Params.SyncId = ++Ctx->ScanSyncId;
  }
  if ((OptSsid != NULL) && (OptSsidLen > 0u) && (OptSsidLen <= 32u)) {
    Params.ParamsLe.SsidLe.SsidLen = OptSsidLen;
    RtlCopyMemory (Params.ParamsLe.SsidLe.Ssid, OptSsid, OptSsidLen);
  }
  RtlFillMemory (Params.ParamsLe.Bssid, 6u, 0xFFu);
  Params.ParamsLe.BssType     = DOT11_BSSTYPE_ANY;
  Params.ParamsLe.ScanType    = 0u; // active
  Params.ParamsLe.NProbes     = -1;
  Params.ParamsLe.ActiveTime  = -1;
  Params.ParamsLe.PassiveTime = -1;
  Params.ParamsLe.HomeTime    = -1;
  Params.ParamsLe.ChannelNum  = 0u;

  Ctx->ScanCompletedPending = FALSE;
  Ctx->ScanInProgress       = TRUE;
  Ctx->ScanStartMs          = QueryTimeMs ();

  Status = BcdcIovarSet (Ctx, "escan", &Params, sizeof (Params), &FwSt);
  if (!NT_SUCCESS (Status) || (FwSt < 0)) {
    Ctx->ScanInProgress = FALSE;
    OsLog ("bcmwifi: J5a escan start failed st=0x%08lx fw=%ld", Status, FwSt);
    return NT_SUCCESS (Status) ? STATUS_UNSUCCESSFUL : Status;
  }

  OsLog ("bcmwifi: J5a escan started sync=%u", Params.SyncId);
  return STATUS_SUCCESS;
}

VOID
BcmHwGetAssocState (PBCM_HW_CTX Ctx, PBOOLEAN OutLinkUp, PBOOLEAN OutNeedTkipRetry, PULONG OutLinkSpeedBps)
{
  if (Ctx == NULL) {
    if (OutLinkUp)        { *OutLinkUp = FALSE; }
    if (OutNeedTkipRetry) { *OutNeedTkipRetry = FALSE; }
    if (OutLinkSpeedBps)  { *OutLinkSpeedBps = 0u; }
    return;
  }
  if (OutLinkUp)        { *OutLinkUp = Ctx->IndicatedUp; }
  if (OutNeedTkipRetry) { *OutNeedTkipRetry = Ctx->NeedTkipRetry; }
  if (OutLinkSpeedBps)  { *OutLinkSpeedBps = Ctx->LinkSpeedBps; }
}

VOID
BcmHwSetNativeMode (PBCM_HW_CTX Ctx, BOOLEAN NativeMode)
{
  if (Ctx == NULL) {
    return;
  }
  Ctx->NativeMode = NativeMode;
  if (NativeMode) {
    Ctx->UsePsk = FALSE;
  }
}

BOOLEAN
BcmHwFindBestBss (
  PBCM_HW_CTX    Hw,
  const UCHAR    *Ssid,
  ULONG          SsidLen,
  const UCHAR    *OptBssid,
  BCM_BSS_ENTRY  *OutEntry
  )
{
  KIRQL    Irql;
  BOOLEAN  CheckBssid = FALSE;
  BOOLEAN  Found = FALSE;
  LONG     BestRssi = -1000;

  if ((Hw == NULL) || (Hw->BssCache == NULL) || (Ssid == NULL) || (SsidLen == 0u) || (OutEntry == NULL)) {
    return FALSE;
  }
  if (OptBssid != NULL) {
    BOOLEAN AllZero = TRUE, AllFf = TRUE;
    for (ULONG k = 0u; k < 6u; k++) {
      if (OptBssid[k] != 0x00u) { AllZero = FALSE; }
      if (OptBssid[k] != 0xFFu) { AllFf = FALSE; }
    }
    CheckBssid = !AllZero && !AllFf;
  }

  KeAcquireSpinLock (&Hw->BssLock, &Irql);
  for (ULONG i = 0u; i < Hw->BssCount; i++) {
    const BCM_BSS_ENTRY *Cand = &Hw->BssCache[i];
    if ((Cand->SsidLen != SsidLen) || (RtlCompareMemory (Cand->Ssid, Ssid, SsidLen) != SsidLen)) {
      continue;
    }
    if (CheckBssid && (RtlCompareMemory (Cand->Bssid, OptBssid, 6u) != 6u)) {
      continue;
    }
    if (!Found || (Cand->Rssi > BestRssi)) {
      *OutEntry = *Cand;
      BestRssi  = Cand->Rssi;
      Found     = TRUE;
    }
  }
  KeReleaseSpinLock (&Hw->BssLock, Irql);
  return Found;
}

NTSTATUS
BcmHwNativeConnect (
  PBCM_HW_CTX  Hw,
  const UCHAR  *Ssid,
  ULONG        SsidLen,
  ULONG        Wsec,
  ULONG        WpaAuth,
  const UCHAR  *WpaIe,
  ULONG        WpaIeLen
  )
{
  NTSTATUS      Status;
  LONG          FwSt = 0;
  ULONG         ValU32;
  BCMF_SSID_LE  SsidLe;

  if ((Hw == NULL) || (Ssid == NULL) || (SsidLen == 0u) || (SsidLen > 32u)) {
    return STATUS_INVALID_PARAMETER;
  }

  Hw->UsePsk           = FALSE;
  Hw->NativeConnecting = FALSE;
  Hw->NativeAssociated = FALSE;
  Hw->CachedReqIeLen   = 0u;
  Hw->CachedRespIeLen  = 0u;
  Hw->NativeEvHead     = 0u;
  Hw->NativeEvTail     = 0u;
  Hw->NativeEvCount    = 0u;
  RtlZeroMemory (Hw->NativeLastBssid, sizeof (Hw->NativeLastBssid));

  Hw->TargetSsidLen = SsidLen;
  RtlZeroMemory (Hw->TargetSsid, sizeof (Hw->TargetSsid));
  RtlCopyMemory (Hw->TargetSsid, Ssid, SsidLen);

  ValU32 = 1u;
  (void)BcdcIoctl (Hw, BRCMF_C_SET_INFRA, TRUE, &ValU32, sizeof (ValU32), &FwSt);
  ValU32 = 0u;
  (void)BcdcIoctl (Hw, BRCMF_C_SET_AUTH, TRUE, &ValU32, sizeof (ValU32), &FwSt);
  (void)BcdcIovarSet (Hw, "sup_wpa", &ValU32, sizeof (ValU32), &FwSt);

  Status = BcdcIoctl (Hw, BRCMF_C_SET_WSEC, TRUE, &Wsec, sizeof (Wsec), &FwSt);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: J5c WLC_SET_WSEC(0x%lx) failed st=0x%08lx fw=%ld", Wsec, Status, FwSt);
    return Status;
  }
  Status = BcdcIoctl (Hw, BRCMF_C_SET_WPA_AUTH, TRUE, &WpaAuth, sizeof (WpaAuth), &FwSt);
  if (!NT_SUCCESS (Status)) {
    OsLog ("bcmwifi: J5c WLC_SET_WPA_AUTH(0x%lx) failed st=0x%08lx fw=%ld", WpaAuth, Status, FwSt);
    return Status;
  }
  if ((WpaIe != NULL) && (WpaIeLen > 0u)) {
    (void)BcdcIovarSet (Hw, "wpaie", WpaIe, WpaIeLen, &FwSt);
  } else {
    (void)BcdcIovarSet (Hw, "wpaie", NULL, 0u, &FwSt);
  }

  RtlZeroMemory (&SsidLe, sizeof (SsidLe));
  SsidLe.SsidLen = SsidLen;
  RtlCopyMemory (SsidLe.Ssid, Ssid, SsidLen);

  Hw->NativeConnecting = TRUE;
  Status = BcdcIoctl (Hw, BRCMF_C_SET_SSID, TRUE, &SsidLe, sizeof (SsidLe), &FwSt);
  OsLog ("bcmwifi: J5c WLC_SET_SSID ssid=\"%s\" wsec=0x%lx wpa_auth=0x%lx wpaie=%lu -> st=0x%08lx fw=%ld",
         Hw->TargetSsid, Wsec, WpaAuth, WpaIeLen, Status, FwSt);
  if (!NT_SUCCESS (Status)) {
    Hw->NativeConnecting = FALSE;
  }
  return Status;
}

NTSTATUS
BcmHwNativeDisconnect (PBCM_HW_CTX Hw)
{
  LONG     FwSt = 0;
  ULONG    Zero = 0u;
  NTSTATUS Status;

  if (Hw == NULL) {
    return STATUS_INVALID_PARAMETER;
  }
  Hw->NativeConnecting = FALSE;
  Hw->NativeAssociated = FALSE;
  Status = BcdcIoctl (Hw, BRCMF_C_DISASSOC, TRUE, NULL, 0u, &FwSt);
  (void)BcdcIovarSet (Hw, "wpaie", NULL, 0u, &FwSt);
  (void)BcdcIoctl (Hw, BRCMF_C_SET_WSEC, TRUE, &Zero, sizeof (Zero), &FwSt);
  (void)BcdcIoctl (Hw, BRCMF_C_SET_WPA_AUTH, TRUE, &Zero, sizeof (Zero), &FwSt);
  OsLog ("bcmwifi: J5c DISASSOC st=0x%08lx fw=%ld", Status, FwSt);
  return Status;
}

NTSTATUS
BcmHwNativeSetKey (
  PBCM_HW_CTX  Hw,
  ULONG        Index,
  ULONG        Algo,
  ULONG        Flags,
  BOOLEAN      IsDelete,
  const UCHAR  *KeyBytes,
  ULONG        KeyLen,
  const UCHAR  *EaOpt,
  const UCHAR  *RxIv6Opt
  )
{
  if (Hw == NULL) {
    return STATUS_INVALID_PARAMETER;
  }
  if (IsDelete) {
    BCMF_WSEC_KEY Key;
    LONG          FwSt = 0;
    NTSTATUS      Status;

    RtlZeroMemory (&Key, sizeof (Key));
    Key.Index = Index;
    Key.Algo  = CRYPTO_ALGO_OFF;
    Key.Flags = Flags;
    if (EaOpt != NULL) {
      RtlCopyMemory (Key.Ea, EaOpt, 6u);
    }
    Status = BcdcIovarSet (Hw, "wsec_key", &Key, sizeof (Key), &FwSt);
    if (!NT_SUCCESS (Status) || (FwSt < 0)) {
      Status = BcdcIoctl (Hw, BRCMF_C_SET_KEY, TRUE, &Key, sizeof (Key), &FwSt);
    }
    HwSecureZero (&Key, sizeof (Key));
    OsLog ("bcmwifi: J5c key delete idx=%lu st=0x%08lx fw=%ld", Index, Status, FwSt);
    return (NT_SUCCESS (Status) && (FwSt >= 0)) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
  }

  return BcmHwInstallKey (Hw, Index, Algo, Flags, KeyBytes, KeyLen, EaOpt, RxIv6Opt);
}

NTSTATUS
BcmHwNativeQueryAssocInfo (PBCM_HW_CTX Hw, BCM_HW_ASSOC_INFO *OutInfo)
{
  BCMF_ASSOC_INFO_HDR Hdr;
  LONG                FwSt = 0;
  ULONG               RateUnits500K = 0u;
  LONG                Rssi = -55;
  UCHAR               Bssid[6];
  KIRQL               Irql;
  LARGE_INTEGER       SysTime;
  BOOLEAN             CacheHit = FALSE;

  if ((Hw == NULL) || (OutInfo == NULL)) {
    return STATUS_INVALID_PARAMETER;
  }
  RtlZeroMemory (OutInfo, sizeof (*OutInfo));

  RtlCopyMemory (Bssid, Hw->Bssid, 6u);
  if (NT_SUCCESS (BcdcIoctl (Hw, BRCMF_C_GET_BSSID, FALSE, Bssid, sizeof (Bssid), &FwSt))) {
    RtlCopyMemory (OutInfo->Bssid, Bssid, 6u);
  } else {
    RtlCopyMemory (OutInfo->Bssid, Hw->Bssid, 6u);
  }

  OutInfo->LinkSpeedBps = 54000000u;
  if (NT_SUCCESS (BcdcIoctl (Hw, BRCMF_C_GET_RATE, FALSE, &RateUnits500K, sizeof (RateUnits500K), &FwSt)) &&
      (RateUnits500K > 0u) && (RateUnits500K <= 2000u)) {
    OutInfo->LinkSpeedBps = RateUnits500K * 500000u;
  }

  if (NT_SUCCESS (BcdcIoctl (Hw, BRCMF_C_GET_RSSI, FALSE, &Rssi, sizeof (Rssi), &FwSt)) &&
      (Rssi >= -110) && (Rssi <= -5)) {
    OutInfo->Rssi = Rssi;
  } else {
    OutInfo->Rssi = -55;
  }
  OutInfo->LinkQuality = RssiToQuality (OutInfo->Rssi);

  RtlZeroMemory (&Hdr, sizeof (Hdr));
  if (NT_SUCCESS (BcdcIovarGet (Hw, "assoc_info", &Hdr, sizeof (Hdr), &FwSt)) && (FwSt >= 0)) {
    ULONG ReqFixed  = 4u + (((Hdr.Flags & WLC_ASSOC_REQ_IS_REASSOC) != 0u) ? 6u : 0u);
    ULONG RespFixed = 6u;
    OutInfo->IsReassoc = ((Hdr.Flags & WLC_ASSOC_REQ_IS_REASSOC) != 0u);

    if (Hdr.ReqLen > ReqFixed) {
      ULONG Len = Hdr.ReqLen - ReqFixed;
      if (Len > BCM_ASSOC_MAX_IES) { Len = BCM_ASSOC_MAX_IES; }
      if (NT_SUCCESS (BcdcIovarGet (Hw, "assoc_req_ies", OutInfo->ReqIes, Len, &FwSt)) && (FwSt >= 0)) {
        OutInfo->ReqIeLen = Len;
      }
    }
    if (Hdr.RespLen > RespFixed) {
      ULONG Len = Hdr.RespLen - RespFixed;
      if (Len > BCM_ASSOC_MAX_IES) { Len = BCM_ASSOC_MAX_IES; }
      if (NT_SUCCESS (BcdcIovarGet (Hw, "assoc_resp_ies", OutInfo->RespIes, Len, &FwSt)) && (FwSt >= 0)) {
        OutInfo->RespIeLen = Len;
      }
    }
  }

  if ((OutInfo->ReqIeLen == 0u) && (Hw->CachedReqIeLen > 0u)) {
    OutInfo->ReqIeLen = Hw->CachedReqIeLen;
    RtlCopyMemory (OutInfo->ReqIes, Hw->CachedReqIes, Hw->CachedReqIeLen);
  }
  if ((OutInfo->RespIeLen == 0u) && (Hw->CachedRespIeLen > 0u)) {
    OutInfo->RespIeLen = Hw->CachedRespIeLen;
    RtlCopyMemory (OutInfo->RespIes, Hw->CachedRespIes, Hw->CachedRespIeLen);
  }

  if (Hw->BssCache != NULL) {
    KeAcquireSpinLock (&Hw->BssLock, &Irql);
    for (ULONG i = 0u; i < Hw->BssCount; i++) {
      if (RtlCompareMemory (Hw->BssCache[i].Bssid, OutInfo->Bssid, 6u) == 6u) {
        const BCM_BSS_ENTRY *Bss = &Hw->BssCache[i];
        OutInfo->Channel       = Bss->Channel;
        OutInfo->Is5G          = Bss->Is5G;
        OutInfo->FreqMhz       = Bss->FreqMhz;
        OutInfo->BeaconPeriod  = Bss->BeaconPeriod;
        OutInfo->Capability    = Bss->Capability;
        OutInfo->HostTimestamp = Bss->HostTimestamp;
        OutInfo->BeaconIeLen   = Bss->IeLen;
        if (Bss->IeLen > 0u) {
          RtlCopyMemory (OutInfo->BeaconIes, Bss->Ies, Bss->IeLen);
        }
        CacheHit = TRUE;
        break;
      }
    }
    KeReleaseSpinLock (&Hw->BssLock, Irql);
  }

  if (!CacheHit) {
    KeQuerySystemTime (&SysTime);
    OutInfo->Channel       = 1u;
    OutInfo->Is5G          = FALSE;
    OutInfo->FreqMhz       = 2412u;
    OutInfo->BeaconPeriod  = 100u;
    OutInfo->Capability    = 0x0431u;
    OutInfo->HostTimestamp = (ULONGLONG)SysTime.QuadPart;
  }

  return STATUS_SUCCESS;
}

NTSTATUS
BcmHwQueryRssi (PBCM_HW_CTX Hw, PLONG OutRssi, PULONG OutLinkQuality)
{
  LONG     Rssi = -55;
  LONG     FwSt = 0;
  NTSTATUS Status;

  if (Hw == NULL) {
    return STATUS_INVALID_PARAMETER;
  }
  Status = BcdcIoctl (Hw, BRCMF_C_GET_RSSI, FALSE, &Rssi, sizeof (Rssi), &FwSt);
  if (!NT_SUCCESS (Status) || (Rssi < -110) || (Rssi > -5)) {
    return NT_SUCCESS (Status) ? STATUS_UNSUCCESSFUL : Status;
  }
  if (OutRssi != NULL)        { *OutRssi = Rssi; }
  if (OutLinkQuality != NULL) { *OutLinkQuality = RssiToQuality (Rssi); }
  return STATUS_SUCCESS;
}
