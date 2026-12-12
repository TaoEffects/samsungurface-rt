/** @file
  Standalone DesignWare MMC Host Controller Driver for Samsung Exynos 5420
  (SM-T805Y / chagalllte).

  Exposes EFI_MMC_HOST_PROTOCOL for EmbeddedPkg/Universal/MmcDxe/MmcDxe.inf on:
    - dw_mmc.0 (0x12200000): Internal eMMC (permanent, 8-bit capable, CMD6 has NO data phase)
    - dw_mmc.2 (0x12220000): External microSD slot (GPIO GPX2_4 active-low, CMD6 HAS data phase)

  Real-Silicon Exynos 5420 Hardware Requirements (verified against SM-T805Y
  arch/arm/mach-exynos/dev-dwmci.c and J0SH1X/Exynos5Pkg):
    1. eMMCP Security Management Unit (SMU) on dw_mmc.0 (0x1200/0x1204/0x120C) MUST be
       configured in bypass (MPSBEGIN0=0, MPSEND0=0xFFFFFFFF, MPSCTRL0=0xF1).
    2. S-Boot leaves UHS_REG (+0x74) DDR bit (BIT16) set on eMMC, which survives controller
       reset and corrupts 4/8-bit SDR reads; UHS_REG MUST be cleared to 0 on reset.
    3. On Exynos 5420 channel 0 (eMMC), CPU PIO reads from the FIFO port do NOT pop the
       FIFO (TBBCNT stays 0); therefore channel 0 uses 32-bit IDMAC DMA with a cache-cleaned
       bounce buffer. Channel 2 (microSD) uses CPU PIO at +0x200 (DATA_240A_OFFSET), with
       an optional DWMMC_USE_IDMAC_FOR_SD toggle.
    4. CTRL_INT_ENABLE (BIT4) is set with INTMASK = 0 so RINTSTS latches cleanly while polled.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/MmcHost.h>

// Set to 1 to also use IDMAC on dw_mmc.2 (microSD); 0 uses CPU PIO at FIFO +0x200
#define DWMMC_USE_IDMAC_FOR_SD  1
// Set to 1 to enable the microSD slot (read/write) via S2MPS11 LDO13/LDO19 + GPY2(0) + GPC2
#define DWMMC_ENABLE_MICROSD    1

//
// DesignWare MMC Register Offsets (Exynos 5420 / Synopsys 2.40a+)
//
#define DWMMC_CTRL          0x000
#define DWMMC_PWREN         0x004
#define DWMMC_CLKDIV        0x008
#define DWMMC_CLKSRC        0x00C
#define DWMMC_CLKENA        0x010
#define DWMMC_TMOUT         0x014
#define DWMMC_CTYPE         0x018
#define DWMMC_BLKSIZ        0x01C
#define DWMMC_BYTCNT        0x020
#define DWMMC_INTMASK       0x024
#define DWMMC_CMDARG        0x028
#define DWMMC_CMD           0x02C
#define DWMMC_RESP0         0x030
#define DWMMC_RESP1         0x034
#define DWMMC_RESP2         0x038
#define DWMMC_RESP3         0x03C
#define DWMMC_RINTSTS       0x044
#define DWMMC_STATUS        0x048
#define DWMMC_FIFOTH        0x04C
#define DWMMC_CDETECT       0x050
#define DWMMC_UHS_REG       0x074
#define DWMMC_BMOD          0x080
#define DWMMC_PLDMND        0x084
#define DWMMC_DBADDR        0x088
#define DWMMC_IDSTS         0x08C
#define DWMMC_IDINTEN       0x090
#define DWMMC_CLKSEL        0x09C
#define DWMMC_CDTHRCTL      0x100
#define DWMMC_DDR200_RDDQS  0x180
#define DWMMC_FIFO_BASE     0x200  // Exynos 5420 DATA_240A_OFFSET (+0x200)

// Exynos 5420 eMMCP Security Management Unit (SMU) registers (dev-dwmci.c)
#define DWMMC_MPSBEGIN0     0x1200
#define DWMMC_MPSEND0       0x1204
#define DWMMC_MPSCTRL0      0x120C
#define MPSCTRL_BYPASS      (BIT7 | BIT6 | BIT5 | BIT4 | BIT0)

// CTRL register bits
#define CTRL_RESET          BIT0
#define CTRL_FIFO_RESET     BIT1
#define CTRL_DMA_RESET      BIT2
#define CTRL_ALL_RESET      (CTRL_RESET | CTRL_FIFO_RESET | CTRL_DMA_RESET)
#define CTRL_INT_ENABLE     BIT4
#define CTRL_USE_IDMAC      BIT25

// CLKENA register bits
#define CLKENA_ENABLE       BIT0

// CTYPE register values
#define CTYPE_1BIT          0x00000000
#define CTYPE_4BIT          0x00000001
#define CTYPE_8BIT          0x00010000

// CMD register bits
#define CMD_RESP_EXP        BIT6
#define CMD_RESP_LEN        BIT7
#define CMD_CHECK_CRC       BIT8
#define CMD_DATA_EXP        BIT9
#define CMD_WR              BIT10
#define CMD_WAIT_PRVDATA    BIT13
#define CMD_STOP_ABORT      BIT14
#define CMD_INIT            BIT15
#define CMD_UPD_CLK         BIT21
#define CMD_USE_HOLD_REG    BIT29
#define CMD_START           BIT31

// RINTSTS bits
#define RINTSTS_RE          BIT1
#define RINTSTS_CMD_DONE    BIT2
#define RINTSTS_DTO         BIT3
#define RINTSTS_RCRC        BIT6
#define RINTSTS_DCRC        BIT7
#define RINTSTS_RTO         BIT8
#define RINTSTS_DRTO        BIT9
#define RINTSTS_HTO         BIT10
#define RINTSTS_FRUN        BIT11
#define RINTSTS_HLE         BIT12
#define RINTSTS_SBE         BIT13
#define RINTSTS_EBE         BIT15
#define RINTSTS_ALL         0xFFFFFFFFU

#define RINTSTS_CMD_ERR     (RINTSTS_RE | RINTSTS_RCRC | RINTSTS_RTO | RINTSTS_HLE)
#define RINTSTS_DATA_ERR    (RINTSTS_DCRC | RINTSTS_DRTO | RINTSTS_FRUN | RINTSTS_SBE | RINTSTS_EBE)

// STATUS register bits
#define STATUS_FIFO_EMPTY   BIT2
#define STATUS_FIFO_FULL    BIT3
#define STATUS_DATA_BUSY    BIT9

// BMOD / IDMAC descriptor bits
#define BMOD_SWRESET        BIT0
#define BMOD_FB             BIT1
#define BMOD_DE             BIT7
#define IDSTS_TI            BIT0
#define IDSTS_RI            BIT1
#define IDSTS_FBE           BIT2
#define IDSTS_DU            BIT4
#define IDSTS_CES           BIT5
#define IDSTS_ERR           (IDSTS_FBE | IDSTS_DU | IDSTS_CES)
#define IDSTS_ALL           0x3FFU

#define DES0_DIC            BIT1
#define DES0_LD             BIT2
#define DES0_FD             BIT3
#define DES0_CH             BIT4
#define DES0_OWN            BIT31

#define DWMMC_DESC_BUF_BYTES  4096U
#define DWMMC_MAX_DMA_BYTES   65536U  // 16 chained 4 KB descriptors (256 B <= 1 page)

// Exynos 5420 microSD GPIOs (gpio-chagall-3g-rev00.h & gpio-samsung.c):
//   GPIO_T_FLASH_DETECT = GPX2(4) at GPIO_R (0x13400000 + 0x0C40), active-low
//   GPIO_T_FLASH_*      = GPC2[0,1,3..6] at GPIO_T (0x13410000 + 0x040), func 2
//   GPIO_TF_EN          = GPY2(0) at GPIO_T (0x13410000 + 0x100), active-high
#define EXYNOS5420_GPX2CON_OFFSET  0x0C40U
#define EXYNOS5420_GPX2DAT_OFFSET  0x0C44U
#define EXYNOS5420_GPX2PUD_OFFSET  0x0C48U
#define GPX2_T_FLASH_DETECT_BIT    BIT4

#define EXYNOS5420_GPIO_T_BASE     0x13410000U
#define EXYNOS5420_GPC2_CON        (EXYNOS5420_GPIO_T_BASE + 0x040U)
#define EXYNOS5420_GPC2_PUD        (EXYNOS5420_GPIO_T_BASE + 0x048U)
#define EXYNOS5420_GPC2_DRV        (EXYNOS5420_GPIO_T_BASE + 0x04CU)
#define EXYNOS5420_GPY2_CON        (EXYNOS5420_GPIO_T_BASE + 0x100U)
#define EXYNOS5420_GPY2_DAT        (EXYNOS5420_GPIO_T_BASE + 0x104U)
#define EXYNOS5420_GPY2_PUD        (EXYNOS5420_GPIO_T_BASE + 0x108U)

// Exynos 5420 HSI2C3 (0x12CD0000) + GPB2(2,3) (0x140100A0) -> S2MPS11 PMIC (0x66)
#define EXYNOS5420_GPB2_CON        0x140100A0U
#define EXYNOS5420_GPB2_PUD        0x140100A8U
#define EXYNOS5420_HSI2C3_BASE     0x12CD0000U
#define CMU_CLKGATE_IP_PERIC       0x10020950U
#define HSI2C3_GATE_BIT            BIT13

#define HSI2C_CTL                  0x00U
#define HSI2C_FIFO_CTL             0x04U
#define HSI2C_TRAILING_CTL         0x08U
#define HSI2C_INT_ENABLE           0x20U
#define HSI2C_FIFO_STATUS          0x30U
#define HSI2C_TX_DATA              0x34U
#define HSI2C_RX_DATA              0x38U
#define HSI2C_CONF                 0x40U
#define HSI2C_AUTO_CONFIG          0x44U
#define HSI2C_TIMEOUT              0x48U
#define HSI2C_TRANS_STATUS         0x50U
#define HSI2C_TIMING_FS1           0x60U
#define HSI2C_TIMING_FS2           0x64U
#define HSI2C_TIMING_FS3           0x68U
#define HSI2C_TIMING_SLA           0x6CU
#define HSI2C_ADDR                 0x70U

#define S2MPS11_I2C_ADDR           0x66U
#define S2MPS11_REG_ID             0x00U
#define S2MPS11_REG_L13CTRL        0x49U  // VMMC2_2.8V_AP (vqmmc for dw_mmc.2)
#define S2MPS11_REG_L19CTRL        0x4FU  // vtf_2.8v
#define S2MPS11_LDO_2V8_ON         0xE8U  // 0xC0 (ON) | ((2800 - 800) / 50 = 0x28)

// Exynos 5420 default SDR CLKSEL from board-universal5420-mmc.c (CIU div = 4)
#define EXYNOS5420_DWMMC_SDR_TIMING  0x03040000U
#define CLKSEL_CIU_DIV(x)            ((((x) >> 24) & 0x7U) + 1U)

// Exynos 5420 CMU FSYS registers (base 0x10010000, mapped DEVICE in chagalllteMem.c)
#define EXYNOS5420_CMU_BASE          0x10010000U
#define CMU_CLK_CPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10120U)
#define CMU_CLK_DPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10128U)
#define CMU_CLK_EPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10130U)
#define CMU_CLK_RPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10140U)
#define CMU_CLK_IPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10150U)
#define CMU_CLK_SPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10160U)
#define CMU_CLK_MPLL_CON0            (EXYNOS5420_CMU_BASE + 0x10180U)
#define CMU_CLK_SRC_FSYS             (EXYNOS5420_CMU_BASE + 0x10244U)
#define CMU_CLK_SRC_MASK_FSYS        (EXYNOS5420_CMU_BASE + 0x10340U)
#define CMU_CLK_DIV_FSYS1            (EXYNOS5420_CMU_BASE + 0x1054CU)
#define CMU_CLK_GATE_IP_FSYS         (EXYNOS5420_CMU_BASE + 0x10944U)
#define EXYNOS5420_XXTI_HZ           24000000U
#define CMU_MUX_SRC_CPLL             1U

#define DWMMC_TIMEOUT_US    500000

#define DWMMC_HOST_SIGNATURE  SIGNATURE_32 ('D', 'W', 'M', 'C')

typedef struct {
  UINT32  Des0;
  UINT32  Des1;
  UINT32  Des2;
  UINT32  Des3;
} DWMMC_IDMAC_DESC;

typedef struct {
  UINT32                  Signature;
  UINTN                   Base;
  UINT32                  Channel;
  BOOLEAN                 IsEmmc;
  BOOLEAN                 UseIdmac;
  BOOLEAN                 ExpectAppCmd;
  BOOLEAN                 HasDeferredCmd;
  BOOLEAN                 AutoStopped;
  BOOLEAN                 FakeCmd12Resp;
  MMC_CMD                 DeferredCmd;
  UINT32                  DeferredArg;
  UINT32                  LastCmdIndex;
  EFI_LBA                 TrueSdxcLastBlock;
  VOID                    *BlockIoNotifyReg;
  UINT32                  PendingDataLen;
  UINT32                  FifoOffset;
  UINT32                  FifoDepth;
  UINT32                  SourceClockHz;
  DWMMC_IDMAC_DESC        *DmaDesc;
  UINT8                   *DmaBounce;
  EFI_GUID                DeviceGuid;
  EFI_HANDLE              Handle;
  EFI_MMC_HOST_PROTOCOL   MmcHost;
} DWMMC_HOST_INSTANCE;

#define DWMMC_FROM_THIS(a)  CR (a, DWMMC_HOST_INSTANCE, MmcHost, DWMMC_HOST_SIGNATURE)

STATIC
UINT32
DwMmcPllRate (
  IN UINTN  Con0
  )
{
  UINT32  Reg;
  UINT32  Mdiv;
  UINT32  Pdiv;
  UINT32  Sdiv;

  Reg = MmioRead32 (Con0);
  if ((Reg & BIT31) == 0) {
    return 0;
  }

  Mdiv = (Reg >> 16) & 0x3FFU;
  Pdiv = (Reg >> 8) & 0x3FU;
  Sdiv = Reg & 0x7U;
  if (Pdiv == 0) {
    return 0;
  }

  return (UINT32)DivU64x32 (MultU64x32 (EXYNOS5420_XXTI_HZ, Mdiv), Pdiv << Sdiv);
}

STATIC
UINT32
DwMmcMuxSourceRate (
  IN UINT32  Source
  )
{
  STATIC CONST UINTN  PllRegs[] = {
    0,
    CMU_CLK_CPLL_CON0,
    CMU_CLK_DPLL_CON0,
    CMU_CLK_MPLL_CON0,
    CMU_CLK_SPLL_CON0,
    CMU_CLK_IPLL_CON0,
    CMU_CLK_EPLL_CON0,
    CMU_CLK_RPLL_CON0
  };

  if (Source == 0) {
    return EXYNOS5420_XXTI_HZ;
  }

  return (Source < ARRAY_SIZE (PllRegs)) ? DwMmcPllRate (PllRegs[Source]) : 0;
}

/**
  Configure CMU sclk_dwmci for channel 0 (eMMC) or channel 2 (microSD) to
  CPLL / 1 (666 MHz -> CIU 166.5 MHz after CLKSEL / 4), returning exact CIU Hz.
**/
STATIC
UINT32
DwMmcInitCmuClock (
  IN UINT32  Channel,
  IN UINT32  ClkSel
  )
{
  UINT32  MuxShift;
  UINT32  DivShift;
  UINT32  GateBit;
  UINT32  Source;
  UINT32  Div;
  UINT32  Rate;

  if (Channel == 0) {
    MuxShift = 8;
    DivShift = 0;
    GateBit  = 12;
  } else {
    MuxShift = 16;
    DivShift = 20;
    GateBit  = 14;
  }

  MmioOr32 (CMU_CLK_GATE_IP_FSYS, 1U << GateBit);
  MmioOr32 (CMU_CLK_SRC_MASK_FSYS, 1U << MuxShift);

  if (DwMmcMuxSourceRate (CMU_MUX_SRC_CPLL) != 0) {
    MmioAndThenOr32 (CMU_CLK_SRC_FSYS, ~(0x7U << MuxShift), CMU_MUX_SRC_CPLL << MuxShift);
    MmioAnd32 (CMU_CLK_DIV_FSYS1, ~(0x3FFU << DivShift));
  }

  Source = (MmioRead32 (CMU_CLK_SRC_FSYS) >> MuxShift) & 0x7U;
  Div    = ((MmioRead32 (CMU_CLK_DIV_FSYS1) >> DivShift) & 0x3FFU) + 1U;
  Rate   = DwMmcMuxSourceRate (Source) / Div;
  if (Rate == 0) {
    return FixedPcdGet32 (PcdDwMmcClockInHz);
  }

  return Rate / CLKSEL_CIU_DIV (ClkSel);
}

STATIC
EFI_STATUS
DwMmcWaitDataNotBusy (
  IN DWMMC_HOST_INSTANCE  *Instance
  )
{
  UINTN  Timeout;

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 10) {
    if ((MmioRead32 (Instance->Base + DWMMC_STATUS) & STATUS_DATA_BUSY) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DwMmcUpdateClock (
  IN DWMMC_HOST_INSTANCE  *Instance
  )
{
  UINTN  Timeout;

  MmioWrite32 (Instance->Base + DWMMC_CMDARG, 0);
  MmioWrite32 (
    Instance->Base + DWMMC_CMD,
    CMD_START | CMD_UPD_CLK | CMD_WAIT_PRVDATA
    );

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 10) {
    if ((MmioRead32 (Instance->Base + DWMMC_CMD) & CMD_START) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  DEBUG ((DEBUG_ERROR, "DwMmcHcDxe[%u]: UpdateClock timeout\n", Instance->Channel));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DwMmcSetClock (
  IN DWMMC_HOST_INSTANCE  *Instance,
  IN UINT32               TargetFreqHz
  )
{
  UINT32      Div;
  EFI_STATUS  Status;

  if (TargetFreqHz == 0) {
    return EFI_INVALID_PARAMETER;
  }

  Status = DwMmcWaitDataNotBusy (Instance);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioWrite32 (Instance->Base + DWMMC_CLKENA, 0);
  MmioWrite32 (Instance->Base + DWMMC_CLKSRC, 0);
  Status = DwMmcUpdateClock (Instance);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (TargetFreqHz >= Instance->SourceClockHz) {
    Div = 0;
  } else {
    Div = (Instance->SourceClockHz + (2 * TargetFreqHz) - 1) / (2 * TargetFreqHz);
    if (Div > 0xFF) {
      Div = 0xFF;
    }
  }

  MmioWrite32 (Instance->Base + DWMMC_CLKDIV, Div);
  Status = DwMmcUpdateClock (Instance);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioWrite32 (Instance->Base + DWMMC_CLKENA, CLKENA_ENABLE);
  return DwMmcUpdateClock (Instance);
}

STATIC
VOID
DwMmcStopIdmac (
  IN DWMMC_HOST_INSTANCE  *Instance
  )
{
  MmioAnd32 (Instance->Base + DWMMC_CTRL, ~CTRL_USE_IDMAC);
  MmioWrite32 (Instance->Base + DWMMC_BMOD, 0);
  MmioWrite32 (Instance->Base + DWMMC_IDSTS, IDSTS_ALL);
}

STATIC
EFI_STATUS
DwMmcResetFifoAndDma (
  IN DWMMC_HOST_INSTANCE  *Instance
  )
{
  UINTN  Timeout;

  MmioOr32 (Instance->Base + DWMMC_CTRL, CTRL_FIFO_RESET | CTRL_DMA_RESET);
  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 10) {
    if ((MmioRead32 (Instance->Base + DWMMC_CTRL) & (CTRL_FIFO_RESET | CTRL_DMA_RESET)) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DwMmcPrepareIdmac (
  IN DWMMC_HOST_INSTANCE  *Instance,
  IN UINT32               DataLen,
  IN BOOLEAN              IsWrite,
  IN CONST VOID           *WriteSrc OPTIONAL
  )
{
  EFI_STATUS        Status;
  UINT32            Count;
  UINT32            Left;
  UINT32            Index;
  UINT32            BlkSiz;
  DWMMC_IDMAC_DESC  *Desc;

  if ((DataLen == 0) || (DataLen > DWMMC_MAX_DMA_BYTES)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = DwMmcResetFifoAndDma (Instance);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioWrite32 (Instance->Base + DWMMC_BMOD, BMOD_SWRESET);
  for (Index = 0; Index < 1000; Index++) {
    if ((MmioRead32 (Instance->Base + DWMMC_BMOD) & BMOD_SWRESET) == 0) {
      break;
    }

    MicroSecondDelay (1);
  }

  MmioWrite32 (Instance->Base + DWMMC_BMOD, 0);

  if (IsWrite) {
    if (WriteSrc != NULL) {
      CopyMem (Instance->DmaBounce, WriteSrc, DataLen);
    }

    WriteBackDataCacheRange (Instance->DmaBounce, DataLen);
  } else {
    InvalidateDataCacheRange (Instance->DmaBounce, DataLen);
  }

  Count = (DataLen + DWMMC_DESC_BUF_BYTES - 1U) / DWMMC_DESC_BUF_BYTES;
  Left  = DataLen;
  for (Index = 0; Index < Count; Index++) {
    Desc       = &Instance->DmaDesc[Index];
    Desc->Des0 = DES0_OWN | DES0_DIC | DES0_CH | ((Index == 0) ? DES0_FD : 0);
    Desc->Des1 = (Left > DWMMC_DESC_BUF_BYTES) ? DWMMC_DESC_BUF_BYTES : Left;
    Desc->Des2 = (UINT32)(UINTN)(Instance->DmaBounce + (Index * DWMMC_DESC_BUF_BYTES));
    Desc->Des3 = (UINT32)(UINTN)(&Instance->DmaDesc[Index + 1]);
    Left      -= Desc->Des1;
  }

  Desc        = &Instance->DmaDesc[Count - 1];
  Desc->Des0 &= ~(DES0_CH | DES0_DIC);
  Desc->Des0 |= DES0_LD;
  Desc->Des3  = 0;
  WriteBackDataCacheRange (Instance->DmaDesc, Count * sizeof (DWMMC_IDMAC_DESC));

  BlkSiz = (DataLen < 512U) ? DataLen : 512U;

  MmioWrite32 (Instance->Base + DWMMC_IDSTS, IDSTS_ALL);
  MmioWrite32 (Instance->Base + DWMMC_IDINTEN, 0);
  MmioWrite32 (Instance->Base + DWMMC_DBADDR, (UINT32)(UINTN)Instance->DmaDesc);
  MmioWrite32 (Instance->Base + DWMMC_TMOUT, 0xFFFFFFFFU);
  MmioWrite32 (Instance->Base + DWMMC_BLKSIZ, BlkSiz);

  // Use single-word bursts & RX watermark 0 (1 word) for small SD transfers (< 512B, e.g. ACMD51 8B / CMD6 64B)
  if (DataLen < 512U) {
    MmioWrite32 (Instance->Base + DWMMC_FIFOTH, (0U << 28) | (0U << 16) | (Instance->FifoDepth / 2));
  } else {
    MmioWrite32 (
      Instance->Base + DWMMC_FIFOTH,
      (2U << 28) | (((Instance->FifoDepth / 2) - 1U) << 16) | (Instance->FifoDepth / 2)
      );
  }

  MmioWrite32 (Instance->Base + DWMMC_BYTCNT, DataLen);

  MmioOr32 (Instance->Base + DWMMC_CTRL, CTRL_USE_IDMAC);
  MmioWrite32 (Instance->Base + DWMMC_BMOD, BMOD_DE | BMOD_FB);
  MmioWrite32 (Instance->Base + DWMMC_PLDMND, 1);

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DwMmcCompleteIdmac (
  IN  DWMMC_HOST_INSTANCE  *Instance,
  IN  UINT32               DataLen,
  IN  BOOLEAN              IsWrite,
  OUT VOID                 *ReadDst OPTIONAL
  )
{
  UINTN             Timeout;
  UINT32            RintSts;
  UINT32            IdSts;
  UINT32            Count;
  UINT32            DoneBit;
  BOOLEAN           DmaDone;
  DWMMC_IDMAC_DESC  *LastDesc;

  Count    = (DataLen + DWMMC_DESC_BUF_BYTES - 1U) / DWMMC_DESC_BUF_BYTES;
  LastDesc = &Instance->DmaDesc[Count - 1];
  DoneBit  = IsWrite ? IDSTS_TI : IDSTS_RI;
  RintSts  = 0;
  IdSts    = 0;
  DmaDone  = FALSE;

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 10) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    IdSts   = MmioRead32 (Instance->Base + DWMMC_IDSTS);
    if (((RintSts & RINTSTS_DATA_ERR) != 0) || ((IdSts & IDSTS_ERR) != 0)) {
      break;
    }

    if ((RintSts & RINTSTS_DTO) != 0) {
      InvalidateDataCacheRange (LastDesc, sizeof (DWMMC_IDMAC_DESC));
      DmaDone = (((IdSts & DoneBit) != 0) || ((LastDesc->Des0 & DES0_OWN) == 0));
      if (DmaDone) {
        break;
      }
    }

    MicroSecondDelay (10);
  }

  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
  DwMmcStopIdmac (Instance);

  if (((RintSts & RINTSTS_DATA_ERR) != 0) || ((IdSts & IDSTS_ERR) != 0) ||
      ((RintSts & RINTSTS_DTO) == 0) || !DmaDone)
  {
    DEBUG ((
      DEBUG_ERROR,
      "DwMmcHcDxe[%u]: IDMAC %a (%uB) failed RINTSTS=0x%08x IDSTS=0x%08x DES0=0x%08x\n",
      Instance->Channel,
      IsWrite ? "write" : "read",
      DataLen,
      RintSts,
      IdSts,
      LastDesc->Des0
      ));
    return (((RintSts & RINTSTS_DATA_ERR) != 0) || ((IdSts & IDSTS_ERR) != 0))
           ? EFI_DEVICE_ERROR
           : EFI_TIMEOUT;
  }

  if (!IsWrite && (ReadDst != NULL)) {
    InvalidateDataCacheRange (Instance->DmaBounce, DataLen);
    CopyMem (ReadDst, Instance->DmaBounce, DataLen);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DwMmcIssueRawCommand (
  IN DWMMC_HOST_INSTANCE  *Instance,
  IN MMC_CMD              MmcCmd,
  IN UINT32               Argument,
  IN BOOLEAN              IsDataCmd,
  IN BOOLEAN              IsWrite
  )
{
  UINT32  CmdIndex;
  UINT32  CmdFlags;
  UINT32  RintSts;
  UINTN   Timeout;

  CmdIndex = MMC_GET_INDX (MmcCmd);
  CmdFlags = CmdIndex | CMD_START | CMD_USE_HOLD_REG;

  if (CmdIndex == 0) {
    CmdFlags |= CMD_INIT;
  } else if (CmdIndex == 12) {
    CmdFlags |= CMD_STOP_ABORT;
  }

  if ((MmcCmd & MMC_CMD_WAIT_RESPONSE) != 0) {
    CmdFlags |= CMD_RESP_EXP;
    if ((MmcCmd & MMC_CMD_LONG_RESPONSE) != 0) {
      CmdFlags |= CMD_RESP_LEN;
    }

    if ((MmcCmd & MMC_CMD_NO_CRC_RESPONSE) == 0) {
      CmdFlags |= CMD_CHECK_CRC;
    }
  }

  if (IsDataCmd) {
    CmdFlags |= CMD_DATA_EXP | CMD_WAIT_PRVDATA;
    if (IsWrite) {
      CmdFlags |= CMD_WR;
    }
  }

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 5) {
    if ((MmioRead32 (Instance->Base + DWMMC_CMD) & CMD_START) == 0) {
      break;
    }

    MicroSecondDelay (5);
  }

  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
  MmioWrite32 (Instance->Base + DWMMC_CMDARG, Argument);
  MmioWrite32 (Instance->Base + DWMMC_CMD, CmdFlags);

  // Wait for CIU to accept the command (CMD_START clears) before polling RINTSTS
  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 5) {
    if ((MmioRead32 (Instance->Base + DWMMC_CMD) & CMD_START) == 0) {
      break;
    }

    MicroSecondDelay (5);
  }

  // On DWMMC, CMD_DONE always fires even after RTO/RCRC/RE (only HLE aborts before CMD_DONE).
  // Waiting for CMD_DONE|HLE guarantees RTO's companion CMD_DONE never leaks into the next command!
  RintSts = 0;
  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 5) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    if ((RintSts & (RINTSTS_CMD_DONE | RINTSTS_HLE)) != 0) {
      RintSts |= MmioRead32 (Instance->Base + DWMMC_RINTSTS);
      break;
    }

    MicroSecondDelay (5);
  }

  if ((Timeout >= DWMMC_TIMEOUT_US) || ((RintSts & RINTSTS_CMD_ERR) != 0)) {
    MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
    return ((Timeout >= DWMMC_TIMEOUT_US) || ((RintSts & RINTSTS_RTO) != 0))
           ? EFI_TIMEOUT
           : EFI_DEVICE_ERROR;
  }

  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_CMD_DONE);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DwMmcResetController (
  IN DWMMC_HOST_INSTANCE  *Instance
  )
{
  UINTN   Timeout;
  UINT32  FifoTh;
  UINT32  HalfDepth;

  MmioWrite32 (Instance->Base + DWMMC_CTRL, CTRL_ALL_RESET);
  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 10) {
    if ((MmioRead32 (Instance->Base + DWMMC_CTRL) & CTRL_ALL_RESET) == 0) {
      break;
    }

    MicroSecondDelay (10);
  }

  if (Timeout >= DWMMC_TIMEOUT_US) {
    DEBUG ((DEBUG_ERROR, "DwMmcHcDxe[%u]: Controller reset timeout\n", Instance->Channel));
    return EFI_TIMEOUT;
  }

  MmioWrite32 (Instance->Base + DWMMC_BMOD, BMOD_SWRESET);
  MmioWrite32 (Instance->Base + DWMMC_BMOD, 0);

  //
  // Put the Exynos 5420 eMMCP Security Management Unit (SMU) in bypass on ch0
  // (dev-dwmci.c: exynos_dwmci_cfg_smu). Without this, eMMC data is blocked.
  //
  if (Instance->IsEmmc) {
    MmioWrite32 (Instance->Base + DWMMC_MPSBEGIN0, 0);
    MmioWrite32 (Instance->Base + DWMMC_MPSEND0, 0xFFFFFFFFU);
    MmioWrite32 (Instance->Base + DWMMC_MPSCTRL0, MPSCTRL_BYPASS);
  }

  //
  // S-Boot leaves UHS_REG DDR bit (BIT16) and possibly HS400 RDDQS_EN set on eMMC,
  // which survive controller reset and cause DCRC + EBE errors in SDR mode. Clear them.
  //
  MmioWrite32 (Instance->Base + DWMMC_UHS_REG, 0);
  MmioWrite32 (Instance->Base + DWMMC_CLKSEL, EXYNOS5420_DWMMC_SDR_TIMING);
  MmioWrite32 (Instance->Base + DWMMC_CDTHRCTL, 0);
  if (Instance->IsEmmc) {
    MmioWrite32 (Instance->Base + DWMMC_DDR200_RDDQS, (0x12U << 16) | (0x14U << 8));
  }

  HalfDepth = Instance->FifoDepth / 2;
  FifoTh    = (2U << 28) | ((HalfDepth - 1) << 16) | HalfDepth;
  MmioWrite32 (Instance->Base + DWMMC_FIFOTH, FifoTh);

  MmioWrite32 (Instance->Base + DWMMC_PWREN, BIT0);
  MmioWrite32 (Instance->Base + DWMMC_CTYPE, CTYPE_1BIT);
  MmioWrite32 (Instance->Base + DWMMC_BLKSIZ, 512);
  MmioWrite32 (Instance->Base + DWMMC_TMOUT, 0xFFFFFFFFU);
  MmioWrite32 (Instance->Base + DWMMC_INTMASK, 0);
  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);

  // Enable internal interrupt status engine (polled via RINTSTS; INTMASK=0 masks GIC)
  MmioWrite32 (Instance->Base + DWMMC_CTRL, CTRL_INT_ENABLE);

  // Start at 400 kHz identification clock
  return DwMmcSetClock (Instance, 400000);
}

//
// EFI_MMC_HOST_PROTOCOL Implementation
//

#if DWMMC_ENABLE_MICROSD
STATIC
VOID
HsI2c3Init (
  VOID
  )
{
  UINT32  Filter;
  UINT32  Temp0;
  UINT32  Temp1;
  UINT32  Temp2;
  UINT32  Div;
  UINT32  SclL;

  // Enable HSI2C3 clock gate and mux GPB2(2)=SDA, GPB2(3)=SCL to SFN(3) + Pull-Up
  MmioOr32 (CMU_CLKGATE_IP_PERIC, HSI2C3_GATE_BIT);
  MmioAndThenOr32 (EXYNOS5420_GPB2_CON, ~(0xFFU << 8), 0x33U << 8);
  MmioAndThenOr32 (EXYNOS5420_GPB2_PUD, ~(0xFU << 4), 0xFU << 4);

  MmioOr32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, BIT31);
  MmioAnd32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, ~BIT31);

  MmioOr32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CONF, 0x7U << 16);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, BIT0 | BIT3);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRAILING_CTL, 0xFU);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_INT_ENABLE, 0);

  // Fast-mode 400 kHz timing from ACLK_66_PERIC (66.6 MHz), matching i2c-exynos5.c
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
HsI2c3XferMsg (
  IN     UINT8    Addr,
  IN     BOOLEAN  IsRead,
  IN     BOOLEAN  Stop,
  IN OUT UINT8    *Buf,
  IN     UINTN    Len
  )
{
  UINT32  Ctl;
  UINT32  Auto;
  UINT32  Fifo;
  UINT32  Trans;
  UINTN   Index;
  UINTN   Waited;

  MmioAnd32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMEOUT, ~BIT31);
  MmioWrite32 (
    EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_CTL,
    BIT0 | BIT1 | (0x20U << 16) | (0x20U << 4)
    );

  Ctl  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL) & ~(BIT6 | BIT7);
  Ctl |= IsRead ? BIT6 : BIT7;
  Auto = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG) & ~(BIT16 | BIT17 | 0xFFFFU);
  if (IsRead) {
    Auto |= BIT16;
  }

  if (Stop) {
    Auto |= BIT17;
  }

  Auto |= (UINT32)Len;

  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_ADDR, ((UINT32)Addr & 0x7FU) << 10);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, Ctl);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto | BIT31);

  Index  = 0;
  Waited = 0;
  if (IsRead) {
    while (Index < Len) {
      if ((MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS) & BIT24) == 0) {
        Buf[Index++] = (UINT8)MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_RX_DATA);
        continue;
      }

      if (Waited++ >= 50000U) {
        return EFI_TIMEOUT;
      }

      MicroSecondDelay (1);
    }

    return EFI_SUCCESS;
  }

  while (Index < Len) {
    if ((MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS) & 0x7FU) < 64U) {
      MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TX_DATA, Buf[Index++]);
      continue;
    }

    if (Waited++ >= 50000U) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  for (Waited = 0; Waited < 50000U; Waited++) {
    Fifo  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS);
    Trans = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100U) &&
        ((Trans == 0U) || (!Stop && (Trans == 0x20000U))))
    {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (1);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
S2mps11ReadReg (
  IN  UINT8  Reg,
  OUT UINT8  *Val
  )
{
  EFI_STATUS  Status;
  UINT8       Tx;

  Tx     = Reg;
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, FALSE, FALSE, &Tx, 1);
  if (EFI_ERROR (Status)) {
    HsI2c3Init ();
    return Status;
  }

  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, TRUE, TRUE, Val, 1);
  if (EFI_ERROR (Status)) {
    HsI2c3Init ();
  }

  return Status;
}

STATIC
EFI_STATUS
S2mps11WriteReg (
  IN UINT8  Reg,
  IN UINT8  Val
  )
{
  EFI_STATUS  Status;
  UINT8       Tx[2];

  Tx[0]  = Reg;
  Tx[1]  = Val;
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, FALSE, TRUE, Tx, 2);
  if (EFI_ERROR (Status)) {
    HsI2c3Init ();
  }

  return Status;
}

STATIC
VOID
DwMmcEnableMicroSdPmicRails (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       PmicId;
  UINT8       Ldo13;
  UINT8       Ldo19;

  PmicId = 0;
  Ldo13  = 0;
  Ldo19  = 0;

  HsI2c3Init ();
  Status = S2mps11ReadReg (S2MPS11_REG_ID, &PmicId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwMmcHcDxe[2]: S2MPS11 PMIC probe on HSI2C3 failed: %r\n", Status));
    return;
  }

  S2mps11ReadReg (S2MPS11_REG_L13CTRL, &Ldo13);
  S2mps11ReadReg (S2MPS11_REG_L19CTRL, &Ldo19);
  DEBUG ((
    DEBUG_INFO,
    "DwMmcHcDxe[2]: S2MPS11 ID=0x%02x before: LDO13(vqmmc)=0x%02x LDO19(vtf)=0x%02x\n",
    PmicId,
    Ldo13,
    Ldo19
    ));

  S2mps11WriteReg (S2MPS11_REG_L13CTRL, S2MPS11_LDO_2V8_ON);
  S2mps11WriteReg (S2MPS11_REG_L19CTRL, S2MPS11_LDO_2V8_ON);

  S2mps11ReadReg (S2MPS11_REG_L13CTRL, &Ldo13);
  S2mps11ReadReg (S2MPS11_REG_L19CTRL, &Ldo19);
  DEBUG ((
    DEBUG_INFO,
    "DwMmcHcDxe[2]: S2MPS11 after:  LDO13(vqmmc)=0x%02x LDO19(vtf)=0x%02x\n",
    Ldo13,
    Ldo19
    ));
}

STATIC
VOID
DwMmcInitMicroSdBoard (
  VOID
  )
{
  UINT32  Pin;

  // Enable S2MPS11 LDO13 (VMMC2_2.8V_AP / vqmmc) and LDO19 (vtf_2.8v) via HSI2C3
  DwMmcEnableMicroSdPmicRails ();

  // Put GPC2[0,1,3..6] in input (no pull) while cycling slot power so card is not back-fed
  for (Pin = 0; Pin <= 6; Pin++) {
    if (Pin == 2) {
      continue;
    }

    MmioAnd32 (EXYNOS5420_GPC2_CON, ~(0xFU << (Pin * 4)));
    MmioAnd32 (EXYNOS5420_GPC2_PUD, ~(0x3U << (Pin * 2)));
  }

  // GPIO_TF_EN = GPY2(0) output LOW for 50 ms
  MmioAndThenOr32 (EXYNOS5420_GPY2_CON, ~0xFU, 0x1U);
  MmioAnd32 (EXYNOS5420_GPY2_PUD, ~0x3U);
  MmioAnd32 (EXYNOS5420_GPY2_DAT, ~BIT0);
  MicroSecondDelay (50000);

  // Route GPC2[0,1,3..6] to func 2 (SD2), pull-none, CLK=LV4 (3), CMD/DAT=LV3 (1)
  for (Pin = 0; Pin <= 6; Pin++) {
    if (Pin == 2) {
      continue;
    }

    MmioAndThenOr32 (EXYNOS5420_GPC2_CON, ~(0xFU << (Pin * 4)), 0x2U << (Pin * 4));
    MmioAnd32 (EXYNOS5420_GPC2_PUD, ~(0x3U << (Pin * 2)));
    MmioAndThenOr32 (
      EXYNOS5420_GPC2_DRV,
      ~(0x3U << (Pin * 2)),
      ((Pin == 0) ? 3U : 1U) << (Pin * 2)
      );
  }

  // Power ON slot (GPY2_0 = HIGH) and wait 20 ms for rail ramp + SD card init
  MmioOr32 (EXYNOS5420_GPY2_DAT, BIT0);
  MicroSecondDelay (20000);
  DEBUG ((DEBUG_INFO, "DwMmcHcDxe[2]: microSD slot powered ON via GPY2(0) (read/write)\n"));
}
#endif

BOOLEAN
EFIAPI
DwMmcIsCardPresent (
  IN EFI_MMC_HOST_PROTOCOL  *This
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  UINTN                GpioBase;
  UINTN                Sample;

  Instance = DWMMC_FROM_THIS (This);

  if (Instance->IsEmmc) {
    // dw_mmc.0 is the permanent soldered internal eMMC
    return TRUE;
  }

#if DWMMC_ENABLE_MICROSD
  // dw_mmc.2 (microSD): GPX2(4) active-low CD, input with PULL-UP
  // (kernel board-universal5410-mmc.c enables PULL_UP on the TF detect line;
  //  a floating CD without a card reads randomly on some boards), debounced 5x 2ms
  GpioBase = FixedPcdGet32 (PcdWakeupGpioBaseAddress);
  MmioAnd32 (GpioBase + EXYNOS5420_GPX2CON_OFFSET, ~(0xFU << 16));
  MmioAndThenOr32 (GpioBase + EXYNOS5420_GPX2PUD_OFFSET, ~(0x3U << 8), (0x2U << 8));  // PUD 10 = pull-up
  MicroSecondDelay (1000);

  for (Sample = 0; Sample < 5; Sample++) {
    if ((MmioRead32 (GpioBase + EXYNOS5420_GPX2DAT_OFFSET) & GPX2_T_FLASH_DETECT_BIT) != 0) {
      return FALSE;
    }

    MicroSecondDelay (2000);
  }

  return TRUE;
#else
  (VOID)GpioBase;
  (VOID)Sample;
  return FALSE;
#endif
}

BOOLEAN
EFIAPI
DwMmcIsReadOnly (
  IN EFI_MMC_HOST_PROTOCOL  *This
  )
{
  // microSD is mounted read/write so the UEFI shell / tools can persist data to it
  (VOID)This;
  return FALSE;
}

EFI_STATUS
EFIAPI
DwMmcBuildDevicePath (
  IN  EFI_MMC_HOST_PROTOCOL     *This,
  OUT EFI_DEVICE_PATH_PROTOCOL  **DevicePath
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  VENDOR_DEVICE_PATH   *Node;

  if (DevicePath == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Instance = DWMMC_FROM_THIS (This);
  Node     = AllocateZeroPool (sizeof (VENDOR_DEVICE_PATH));
  if (Node == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Node->Header.Type      = HARDWARE_DEVICE_PATH;
  Node->Header.SubType   = HW_VENDOR_DP;
  Node->Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH));
  Node->Header.Length[1] = (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8);
  CopyGuid (&Node->Guid, &Instance->DeviceGuid);

  *DevicePath = (EFI_DEVICE_PATH_PROTOCOL *)Node;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
DwMmcNotifyState (
  IN EFI_MMC_HOST_PROTOCOL  *This,
  IN MMC_STATE              State
  )
{
  DWMMC_HOST_INSTANCE  *Instance;

  Instance = DWMMC_FROM_THIS (This);

  switch (State) {
    case MmcHwInitializationState:
      Instance->ExpectAppCmd   = FALSE;
      Instance->HasDeferredCmd = FALSE;
      Instance->AutoStopped    = FALSE;
      Instance->FakeCmd12Resp  = FALSE;
#if DWMMC_ENABLE_MICROSD
      if (!Instance->IsEmmc) {
        DwMmcInitMicroSdBoard ();
      }
#endif
      return DwMmcResetController (Instance);

    case MmcIdleState:
    case MmcReadyState:
    case MmcIdentificationState:
    case MmcTransferState:
      // MmcBlockIo.c calls NotifyState(MmcTransferState) after every single block transfer;
      // do not gate/re-program the clock once SetIos/StandBy has configured it.
      return EFI_SUCCESS;

    case MmcStandByState:
      if (!Instance->IsEmmc) {
        return DwMmcSetClock (Instance, 25000000);
      }

      return EFI_SUCCESS;

    default:
      return EFI_SUCCESS;
  }
}

EFI_STATUS
EFIAPI
DwMmcSendCommand (
  IN EFI_MMC_HOST_PROTOCOL  *This,
  IN MMC_CMD                MmcCmd,
  IN UINT32                 Argument
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  UINT32               CmdIndex;
  BOOLEAN              IsDataCmd;
  BOOLEAN              IsWrite;
  UINT32               DataLen;
  EFI_STATUS           Status;

  Instance               = DWMMC_FROM_THIS (This);
  CmdIndex               = MMC_GET_INDX (MmcCmd);
  Instance->LastCmdIndex = CmdIndex;
  IsDataCmd              = FALSE;

  if (!Instance->IsEmmc) {
    DEBUG ((DEBUG_INFO, "DwMmcHcDxe[2]: CMD%u arg=0x%08x\n", CmdIndex, Argument));
  }

  IsWrite   = FALSE;
  DataLen   = 512;

  Instance->FakeCmd12Resp = FALSE;

  // Neither dw_mmc.0 (eMMC) nor dw_mmc.2 (microSD memory) is an SDIO slot
  if (!Instance->ExpectAppCmd && (CmdIndex == 5)) {
    return EFI_TIMEOUT;
  }

  //
  // MmcBlockIo.c polls CMD13 before issuing CMD12 after multi-block transfers.
  // Because DwMmcReadBlockData/DwMmcWriteBlockData already issued CMD12 right after
  // DTO so the card returned to TRAN state cleanly, absorb the redundant CMD12 here.
  //
  if (!Instance->ExpectAppCmd && (CmdIndex == 12) && Instance->AutoStopped) {
    Instance->AutoStopped   = FALSE;
    Instance->FakeCmd12Resp = TRUE;
    return EFI_SUCCESS;
  }

  //
  // Defer block read/write commands (CMD17/18/24/25) until ReadBlockData/WriteBlockData
  // supplies the exact byte Length and Buffer (MmcBlockIo.c never calls ReceiveResponse
  // between SendCommand and ReadBlockData/WriteBlockData). This enables true multi-block
  // chained IDMAC transfers and avoids the edk2 MmcBlockIo.c single-block infinite loop.
  //
  if (!Instance->ExpectAppCmd &&
      ((CmdIndex == 17) || (CmdIndex == 18) || (CmdIndex == 24) || (CmdIndex == 25)))
  {
    Instance->HasDeferredCmd = TRUE;
    Instance->DeferredCmd    = MmcCmd;
    Instance->DeferredArg    = Argument;
    Instance->AutoStopped    = FALSE;
    return EFI_SUCCESS;
  }

  //
  // Protocol-accurate data-phase classification for non-block commands (eMMC vs SD):
  //   - CMD6: eMMC SWITCH has NO data phase; SD SWITCH_FUNC returns 64 bytes.
  //   - CMD8: eMMC SEND_EXT_CSD returns 512 bytes; SD SEND_IF_COND has NO data phase.
  //   - ACMD51 (after CMD55): SD SEND_SCR returns 8 bytes.
  //   - ACMD13 (after CMD55): SD SD_STATUS returns 64 bytes.
  //
  if (Instance->ExpectAppCmd) {
    Instance->ExpectAppCmd = FALSE;
    if (CmdIndex == 51) {
      IsDataCmd = TRUE;
      DataLen   = 8;
    } else if (CmdIndex == 13) {
      IsDataCmd = TRUE;
      DataLen   = 64;
    }
  } else {
    switch (CmdIndex) {
      case 6:
        if (!Instance->IsEmmc) {
          IsDataCmd = TRUE;
          DataLen   = 64;
        }
        break;

      case 8:
        if (Instance->IsEmmc) {
          IsDataCmd = TRUE;
          DataLen   = 512;
        }
        break;

      case 55:
        Instance->ExpectAppCmd = TRUE;
        break;

      default:
        break;
    }
  }

  if ((CmdIndex != 0) && (CmdIndex != 12) && (CmdIndex != 13)) {
    DwMmcWaitDataNotBusy (Instance);
  }

  Instance->PendingDataLen = 0;

  if (IsDataCmd) {
    Instance->PendingDataLen = DataLen;
    if (Instance->UseIdmac) {
      Status = DwMmcPrepareIdmac (Instance, DataLen, IsWrite, NULL);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    } else {
      DwMmcStopIdmac (Instance);
      DwMmcResetFifoAndDma (Instance);
      MmioWrite32 (Instance->Base + DWMMC_BLKSIZ, DataLen);
      MmioWrite32 (Instance->Base + DWMMC_BYTCNT, DataLen);
    }
  }

  Status = DwMmcIssueRawCommand (Instance, MmcCmd, Argument, IsDataCmd, IsWrite);
  if (EFI_ERROR (Status) && IsDataCmd && Instance->UseIdmac) {
    DwMmcStopIdmac (Instance);
  }

  return Status;
}

EFI_STATUS
EFIAPI
DwMmcReceiveResponse (
  IN  EFI_MMC_HOST_PROTOCOL  *This,
  IN  MMC_RESPONSE_TYPE      Type,
  OUT UINT32                 *Buffer
  )
{
  DWMMC_HOST_INSTANCE  *Instance;

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Instance = DWMMC_FROM_THIS (This);

  if (Instance->FakeCmd12Resp) {
    Instance->FakeCmd12Resp = FALSE;
    Buffer[0]               = 0x00000900U; // STATE_TRAN | READY_FOR_DATA
    return EFI_SUCCESS;
  }

  if (Type == MMC_RESPONSE_TYPE_R2) {
    Buffer[0] = MmioRead32 (Instance->Base + DWMMC_RESP0);
    Buffer[1] = MmioRead32 (Instance->Base + DWMMC_RESP1);
    Buffer[2] = MmioRead32 (Instance->Base + DWMMC_RESP2);
    Buffer[3] = MmioRead32 (Instance->Base + DWMMC_RESP3);

    //
    // Session-8 (contre-expertise GPT-6.2) : decodage en direct des reponses
    // d'identification SD. Journalisation seule, aucun changement de comportement.
    // Conventions de decodage = macros MmcDxe (Mmc.h) pour rester coherant
    // avec le correctif SDXC ci-dessous.
    //
    if (!Instance->IsEmmc && (Instance->LastCmdIndex == 2U)) {
      CHAR8  Pnm[6];
      Pnm[0] = (CHAR8)((Buffer[2] >> 24) & 0xFFU);
      Pnm[1] = (CHAR8)((Buffer[2] >> 16) & 0xFFU);
      Pnm[2] = (CHAR8)((Buffer[2] >> 8) & 0xFFU);
      Pnm[3] = (CHAR8)(Buffer[2] & 0xFFU);
      Pnm[4] = (CHAR8)((Buffer[1] >> 24) & 0xFFU);
      Pnm[5] = '\0';
      DEBUG ((
        DEBUG_INFO,
        "DwMmcHcDxe[2]: CID %08x %08x %08x %08x  MID=0x%02x OID=0x%04x PNM=%a PSN=0x%04x%04x\n",
        Buffer[0], Buffer[1], Buffer[2], Buffer[3],
        (UINT32)((Buffer[3] >> 16) & 0xFFU),
        (UINT32)(Buffer[3] & 0xFFFFU),
        Pnm,
        (UINT32)((Buffer[1] >> 16) & 0xFFFFU), (UINT32)((Buffer[0] >> 16) & 0xFFFFU)
        ));
    }
    if (!Instance->IsEmmc && (Instance->LastCmdIndex == 9U)) {
      UINT32  CsdVer = (Buffer[3] >> 30) & 0x3U;
      DEBUG ((
        DEBUG_INFO,
        "DwMmcHcDxe[2]: CSD %08x %08x %08x %08x  ver=%u CCC=0x%03x TRAN_SPEED=0x%02x\n",
        Buffer[0], Buffer[1], Buffer[2], Buffer[3], CsdVer,
        (UINT32)(Buffer[2] >> 20), (UINT32)(Buffer[3] & 0xFFU)
        ));
      if (CsdVer == 1U) {
        UINT32 CSize = ((Buffer[2] & 0x3FU) << 16) | ((Buffer[1] >> 16) & 0xFFFFU);
        DEBUG ((
          DEBUG_INFO,
          "DwMmcHcDxe[2]: CSD v2.0 : C_SIZE=%u -> %u MiB (SDHC/SDXC, blocs de 512)\n",
          CSize,
          (UINT32)(((UINT64)(CSize + 1U) * 524288ULL) / 1048576ULL)
          ));
      } else if (CsdVer == 0U) {
        UINT32 CSize  = ((Buffer[1] >> 30) & 0x3U) | ((Buffer[2] & 0x3FFU) << 2);
        UINT32 BlkLen = (Buffer[2] >> 16) & 0xFU;
        UINT32 Mult   = (Buffer[1] >> 15) & 0x7U;
        DEBUG ((
          DEBUG_INFO,
          "DwMmcHcDxe[2]: CSD v1.0 : C_SIZE=%u READ_BL_LEN=%u MULT=%u -> %u MiB (SDSC)\n",
          CSize, BlkLen, Mult,
          (UINT32)(((UINT64)(CSize + 1U) * (1ULL << (BlkLen + Mult + 2U))) / 1048576ULL)
          ));
      }
    }

    //
    // Work around upstream edk2 EmbeddedPkg/MmcDxe/Mmc.h:42 SDXC >32 GB bug:
    // HC_MMC_CSD_GET_DEVICESIZE masks (Response[2] & 0x40) instead of 0x3F,
    // truncating 22-bit CSD v2.0 C_SIZE to 16 bits. Record the true LastBlock here.
    //
    if (!Instance->IsEmmc && (Instance->LastCmdIndex == 9U) && (((Buffer[3] >> 30) & 0x3U) == 1U)) {
      UINT32  CSize = ((Buffer[2] & 0x3FU) << 16) | ((Buffer[1] >> 16) & 0xFFFFU);
      Instance->TrueSdxcLastBlock = MultU64x32 ((UINT64)(CSize + 1U), 1024U) - 1ULL;
    }
  } else {
    Buffer[0] = MmioRead32 (Instance->Base + DWMMC_RESP0);

    if (!Instance->IsEmmc) {
      if (Instance->LastCmdIndex == 41U) {
        DEBUG ((
          DEBUG_INFO,
          "DwMmcHcDxe[2]: ACMD41 OCR=0x%08x  busy=%u CCS=%u (CCS=1 => adressage par blocs 512, SDHC/SDXC)\n",
          Buffer[0],
          (UINT32)((Buffer[0] >> 31) & 1U),
          (UINT32)((Buffer[0] >> 30) & 1U)
          ));
      } else if (Instance->LastCmdIndex == 8U) {
        DEBUG ((
          DEBUG_INFO,
          "DwMmcHcDxe[2]: CMD8 SEND_IF_COND echo=0x%08x (0x1AA attendu si carte v2.0)\n",
          Buffer[0]
          ));
      }
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DwMmcReadPio (
  IN  DWMMC_HOST_INSTANCE  *Instance,
  IN  UINT32               Length,
  OUT UINT32               *Buffer
  )
{
  UINTN   WordsTotal;
  UINTN   WordsRead;
  UINTN   Timeout;
  UINT32  RintSts;

  WordsTotal = Length / sizeof (UINT32);
  WordsRead  = 0;
  Timeout    = DWMMC_TIMEOUT_US;

  while (WordsRead < WordsTotal) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    if ((RintSts & RINTSTS_DATA_ERR) != 0) {
      DEBUG ((DEBUG_ERROR, "DwMmcHcDxe[%u]: PIO read error RINTSTS=0x%08x\n", Instance->Channel, RintSts));
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return EFI_DEVICE_ERROR;
    }

    if ((MmioRead32 (Instance->Base + DWMMC_STATUS) & STATUS_FIFO_EMPTY) == 0) {
      Buffer[WordsRead++] = MmioRead32 (Instance->Base + Instance->FifoOffset);
      Timeout             = DWMMC_TIMEOUT_US;
    } else {
      if (Timeout == 0) {
        MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
        return EFI_TIMEOUT;
      }

      MicroSecondDelay (5);
      Timeout = (Timeout > 5) ? (Timeout - 5) : 0;
    }
  }

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 5) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    if ((RintSts & RINTSTS_DTO) != 0) {
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return EFI_SUCCESS;
    }

    if ((RintSts & RINTSTS_DATA_ERR) != 0) {
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return EFI_DEVICE_ERROR;
    }

    MicroSecondDelay (5);
  }

  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DwMmcWritePio (
  IN DWMMC_HOST_INSTANCE  *Instance,
  IN UINT32               Length,
  IN CONST UINT32         *Buffer
  )
{
  UINTN   WordsTotal;
  UINTN   WordsWritten;
  UINTN   Timeout;
  UINT32  RintSts;

  WordsTotal   = Length / sizeof (UINT32);
  WordsWritten = 0;
  Timeout      = DWMMC_TIMEOUT_US;

  while (WordsWritten < WordsTotal) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    if ((RintSts & RINTSTS_DATA_ERR) != 0) {
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return EFI_DEVICE_ERROR;
    }

    if ((MmioRead32 (Instance->Base + DWMMC_STATUS) & STATUS_FIFO_FULL) == 0) {
      MmioWrite32 (Instance->Base + Instance->FifoOffset, Buffer[WordsWritten++]);
      Timeout = DWMMC_TIMEOUT_US;
    } else {
      if (Timeout == 0) {
        MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
        return EFI_TIMEOUT;
      }

      MicroSecondDelay (5);
      Timeout = (Timeout > 5) ? (Timeout - 5) : 0;
    }
  }

  for (Timeout = 0; Timeout < DWMMC_TIMEOUT_US; Timeout += 5) {
    RintSts = MmioRead32 (Instance->Base + DWMMC_RINTSTS);
    if ((RintSts & RINTSTS_DTO) != 0) {
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return DwMmcWaitDataNotBusy (Instance);
    }

    if ((RintSts & RINTSTS_DATA_ERR) != 0) {
      MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
      return EFI_DEVICE_ERROR;
    }

    MicroSecondDelay (5);
  }

  MmioWrite32 (Instance->Base + DWMMC_RINTSTS, RINTSTS_ALL);
  return EFI_TIMEOUT;
}

EFI_STATUS
EFIAPI
DwMmcReadBlockData (
  IN  EFI_MMC_HOST_PROTOCOL  *This,
  IN  EFI_LBA                Lba,
  IN  UINTN                  Length,
  OUT UINT32                 *Buffer
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  EFI_STATUS           Status;
  UINTN                Remaining;
  UINT8                *OutPtr;
  UINT32               CurArg;
  UINT32               ChunkBytes;
  UINT32               ChunkBlocks;
  MMC_CMD              ChunkCmd;
  BOOLEAN              SectorAddressed;

  if ((Buffer == NULL) || (Length == 0) || ((Length % sizeof (UINT32)) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Instance = DWMMC_FROM_THIS (This);

  //
  // Non-deferred single-block data command (CMD8 EXT_CSD, ACMD51 SCR, SD CMD6)
  //
  if (!Instance->HasDeferredCmd) {
    if (Instance->UseIdmac) {
      return DwMmcCompleteIdmac (Instance, (UINT32)Length, FALSE, Buffer);
    }

    return DwMmcReadPio (Instance, (UINT32)Length, Buffer);
  }

  //
  // Deferred CMD17/CMD18 block read with multi-block chained IDMAC (up to 64 KB/chunk)
  //
  Instance->HasDeferredCmd = FALSE;
  CurArg                   = Instance->DeferredArg;
  SectorAddressed          = (Lba == 0) ? TRUE : (CurArg == (UINT32)Lba);
  Remaining                = Length;
  OutPtr                   = (UINT8 *)Buffer;

  while (Remaining > 0) {
    ChunkBytes  = (Remaining > DWMMC_MAX_DMA_BYTES) ? DWMMC_MAX_DMA_BYTES : (UINT32)Remaining;
    ChunkBlocks = (ChunkBytes >= 512U) ? (ChunkBytes / 512U) : 1U;
    ChunkCmd    = (ChunkBlocks > 1U) ? MMC_CMD18 : MMC_CMD17;

    DwMmcWaitDataNotBusy (Instance);

    if (Instance->UseIdmac) {
      Status = DwMmcPrepareIdmac (Instance, ChunkBytes, FALSE, NULL);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    } else {
      DwMmcStopIdmac (Instance);
      DwMmcResetFifoAndDma (Instance);
      MmioWrite32 (Instance->Base + DWMMC_BLKSIZ, (ChunkBytes < 512U) ? ChunkBytes : 512U);
      MmioWrite32 (Instance->Base + DWMMC_BYTCNT, ChunkBytes);
    }

    Status = DwMmcIssueRawCommand (Instance, ChunkCmd, CurArg, TRUE, FALSE);
    if (EFI_ERROR (Status)) {
      if (Instance->UseIdmac) {
        DwMmcStopIdmac (Instance);
      }

      return Status;
    }

    if (Instance->UseIdmac) {
      Status = DwMmcCompleteIdmac (Instance, ChunkBytes, FALSE, OutPtr);
    } else {
      Status = DwMmcReadPio (Instance, ChunkBytes, (UINT32 *)OutPtr);
    }

    if (EFI_ERROR (Status)) {
      if (ChunkBlocks > 1U) {
        DwMmcIssueRawCommand (Instance, MMC_CMD12, 0, FALSE, FALSE);
        DwMmcWaitDataNotBusy (Instance);
      }

      return Status;
    }

    if (ChunkBlocks > 1U) {
      Status = DwMmcIssueRawCommand (Instance, MMC_CMD12, 0, FALSE, FALSE);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      DwMmcWaitDataNotBusy (Instance);
      Instance->AutoStopped = TRUE;
    }

    OutPtr    += ChunkBytes;
    Remaining -= ChunkBytes;
    CurArg    += SectorAddressed ? ChunkBlocks : ChunkBytes;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
DwMmcWriteBlockData (
  IN EFI_MMC_HOST_PROTOCOL  *This,
  IN EFI_LBA                Lba,
  IN UINTN                  Length,
  IN UINT32                 *Buffer
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  EFI_STATUS           Status;
  UINTN                Remaining;
  CONST UINT8          *InPtr;
  UINT32               CurArg;
  UINT32               ChunkBytes;
  UINT32               ChunkBlocks;
  MMC_CMD              ChunkCmd;
  BOOLEAN              SectorAddressed;

  if ((Buffer == NULL) || (Length == 0) || ((Length % sizeof (UINT32)) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Instance = DWMMC_FROM_THIS (This);

  if (!Instance->HasDeferredCmd) {
    return DwMmcWritePio (Instance, (UINT32)Length, Buffer);
  }

  Instance->HasDeferredCmd = FALSE;
  CurArg                   = Instance->DeferredArg;
  SectorAddressed          = (Lba == 0) ? TRUE : (CurArg == (UINT32)Lba);
  Remaining                = Length;
  InPtr                    = (CONST UINT8 *)Buffer;

  while (Remaining > 0) {
    ChunkBytes  = (Remaining > DWMMC_MAX_DMA_BYTES) ? DWMMC_MAX_DMA_BYTES : (UINT32)Remaining;
    ChunkBlocks = (ChunkBytes >= 512U) ? (ChunkBytes / 512U) : 1U;
    ChunkCmd    = (ChunkBlocks > 1U) ? MMC_CMD25 : MMC_CMD24;

    DwMmcWaitDataNotBusy (Instance);

    if (Instance->UseIdmac) {
      Status = DwMmcPrepareIdmac (Instance, ChunkBytes, TRUE, InPtr);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    } else {
      DwMmcStopIdmac (Instance);
      DwMmcResetFifoAndDma (Instance);
      MmioWrite32 (Instance->Base + DWMMC_BLKSIZ, (ChunkBytes < 512U) ? ChunkBytes : 512U);
      MmioWrite32 (Instance->Base + DWMMC_BYTCNT, ChunkBytes);
    }

    Status = DwMmcIssueRawCommand (Instance, ChunkCmd, CurArg, TRUE, TRUE);
    if (EFI_ERROR (Status)) {
      if (Instance->UseIdmac) {
        DwMmcStopIdmac (Instance);
      }

      return Status;
    }

    if (Instance->UseIdmac) {
      Status = DwMmcCompleteIdmac (Instance, ChunkBytes, TRUE, NULL);
    } else {
      Status = DwMmcWritePio (Instance, ChunkBytes, (CONST UINT32 *)InPtr);
    }

    if (EFI_ERROR (Status)) {
      if (ChunkBlocks > 1U) {
        DwMmcIssueRawCommand (Instance, MMC_CMD12, 0, FALSE, FALSE);
        DwMmcWaitDataNotBusy (Instance);
      }

      return Status;
    }

    if (ChunkBlocks > 1U) {
      Status = DwMmcIssueRawCommand (Instance, MMC_CMD12, 0, FALSE, FALSE);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      Instance->AutoStopped = TRUE;
    }

    DwMmcWaitDataNotBusy (Instance);

    InPtr     += ChunkBytes;
    Remaining -= ChunkBytes;
    CurArg    += SectorAddressed ? ChunkBlocks : ChunkBytes;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
DwMmcSetIos (
  IN EFI_MMC_HOST_PROTOCOL  *This,
  IN UINT32                 BusClockFreq,
  IN UINT32                 BusWidth,
  IN UINT32                 TimingMode
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  EFI_STATUS           Status;

  Instance = DWMMC_FROM_THIS (This);

  //
  // Stay in rock-solid 26 MHz SDR mode (UHS_REG = 0, CLKSEL = 0x03040000).
  // Reject DDR52 and HS52 so MmcDxe steps down cleanly to EMMCHS26 (26 MHz 8-bit SDR),
  // matching board-universal5420-mmc.c sdr_timing without requiring phase tuning.
  //
  if ((TimingMode == EMMCHS52DDR1V2) ||
      (TimingMode == EMMCHS52DDR1V8) ||
      (TimingMode == EMMCHS52))
  {
    return EFI_UNSUPPORTED;
  }

  DEBUG ((
    DEBUG_INFO,
    "DwMmcHcDxe[%u]: SetIos freq=%u width=%u timing=%u (ciu=%u)\n",
    Instance->Channel,
    BusClockFreq,
    BusWidth,
    TimingMode,
    Instance->SourceClockHz
    ));

  MmioWrite32 (Instance->Base + DWMMC_UHS_REG, 0);
  MmioWrite32 (Instance->Base + DWMMC_CLKSEL, EXYNOS5420_DWMMC_SDR_TIMING);

  if (BusWidth == 8) {
    MmioWrite32 (Instance->Base + DWMMC_CTYPE, CTYPE_8BIT);
  } else if (BusWidth == 4) {
    MmioWrite32 (Instance->Base + DWMMC_CTYPE, CTYPE_4BIT);
  } else if (BusWidth == 1) {
    MmioWrite32 (Instance->Base + DWMMC_CTYPE, CTYPE_1BIT);
  }

  if (BusClockFreq > 0) {
    if (BusClockFreq > 25000000) {
      BusClockFreq = 25000000;
    }

    Status = DwMmcSetClock (Instance, BusClockFreq);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

BOOLEAN
EFIAPI
DwMmcIsMultiBlock (
  IN EFI_MMC_HOST_PROTOCOL  *This
  )
{
  return TRUE;
}

STATIC
VOID
EFIAPI
DwMmcFixSdxcLastBlockNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  DWMMC_HOST_INSTANCE       *Instance;
  EFI_STATUS                Status;
  UINTN                     HandleSize;
  EFI_HANDLE                Handle;
  EFI_DEVICE_PATH_PROTOCOL  *DevPath;
  VENDOR_DEVICE_PATH        *Vendor;
  EFI_BLOCK_IO_PROTOCOL     *BlockIo;

  Instance = (DWMMC_HOST_INSTANCE *)Context;
  if ((Instance == NULL) || (Instance->TrueSdxcLastBlock == 0)) {
    return;
  }

  for ( ; ; ) {
    HandleSize = sizeof (EFI_HANDLE);
    Status     = gBS->LocateHandle (
                        ByRegisterNotify,
                        NULL,
                        Instance->BlockIoNotifyReg,
                        &HandleSize,
                        &Handle
                        );
    if (EFI_ERROR (Status)) {
      break;
    }

    Status = gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&DevPath);
    if (EFI_ERROR (Status) || (DevPath == NULL)) {
      continue;
    }

    if ((DevicePathType (DevPath) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (DevPath) == HW_VENDOR_DP) &&
        IsDevicePathEnd (NextDevicePathNode (DevPath)))
    {
      Vendor = (VENDOR_DEVICE_PATH *)DevPath;
      if (CompareGuid (&Vendor->Guid, &Instance->DeviceGuid)) {
        Status = gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
        if (!EFI_ERROR (Status) && (BlockIo != NULL) && (BlockIo->Media != NULL) &&
            (BlockIo->Media->LastBlock < Instance->TrueSdxcLastBlock))
        {
          BlockIo->Media->LastBlock = Instance->TrueSdxcLastBlock;
          DEBUG ((
            DEBUG_INFO,
            "DwMmcHcDxe[%u]: Corrected SDXC LastBlock to 0x%lx (%lu MiB, read-only=%u)\n",
            Instance->Channel,
            (UINT64)BlockIo->Media->LastBlock,
            DivU64x32 (BlockIo->Media->LastBlock + 1ULL, 2048U),
            BlockIo->Media->ReadOnly ? 1U : 0U
            ));
        }
      }
    }
  }
}

STATIC
EFI_STATUS
DwMmcRegisterController (
  IN UINTN     BaseAddress,
  IN UINT32    Channel,
  IN BOOLEAN   IsEmmc,
  IN EFI_GUID  *DeviceGuid
  )
{
  DWMMC_HOST_INSTANCE  *Instance;
  EFI_STATUS           Status;
  UINT8                *DmaPool;

  Instance = AllocateZeroPool (sizeof (DWMMC_HOST_INSTANCE));
  if (Instance == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Instance->Signature     = DWMMC_HOST_SIGNATURE;
  Instance->Base          = BaseAddress;
  Instance->Channel       = Channel;
  Instance->IsEmmc        = IsEmmc;
  Instance->UseIdmac      = IsEmmc ? TRUE : (DWMMC_USE_IDMAC_FOR_SD != 0);
  Instance->FifoOffset    = FixedPcdGet32 (PcdDwMmcFifoOffset);
  Instance->FifoDepth     = FixedPcdGet32 (PcdDwMmcFifoDepth);
  Instance->SourceClockHz = DwMmcInitCmuClock (Channel, EXYNOS5420_DWMMC_SDR_TIMING);
  CopyGuid (&Instance->DeviceGuid, DeviceGuid);

  if (Instance->UseIdmac) {
    DmaPool = AllocatePages (EFI_SIZE_TO_PAGES (EFI_PAGE_SIZE + DWMMC_MAX_DMA_BYTES));
    if (DmaPool == NULL) {
      FreePool (Instance);
      return EFI_OUT_OF_RESOURCES;
    }

    ZeroMem (DmaPool, EFI_PAGE_SIZE + DWMMC_MAX_DMA_BYTES);
    Instance->DmaDesc   = (DWMMC_IDMAC_DESC *)DmaPool;
    Instance->DmaBounce = DmaPool + EFI_PAGE_SIZE;
  }

  Instance->MmcHost.Revision        = MMC_HOST_PROTOCOL_REVISION;
  Instance->MmcHost.IsCardPresent   = DwMmcIsCardPresent;
  Instance->MmcHost.IsReadOnly      = DwMmcIsReadOnly;
  Instance->MmcHost.BuildDevicePath = DwMmcBuildDevicePath;
  Instance->MmcHost.NotifyState     = DwMmcNotifyState;
  Instance->MmcHost.SendCommand     = DwMmcSendCommand;
  Instance->MmcHost.ReceiveResponse = DwMmcReceiveResponse;
  Instance->MmcHost.ReadBlockData   = DwMmcReadBlockData;
  Instance->MmcHost.WriteBlockData  = DwMmcWriteBlockData;
  Instance->MmcHost.SetIos          = DwMmcSetIos;
  Instance->MmcHost.IsMultiBlock    = DwMmcIsMultiBlock;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Instance->Handle,
                  &gEmbeddedMmcHostProtocolGuid,
                  &Instance->MmcHost,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    FreePool (Instance);
    return Status;
  }

  if (!IsEmmc) {
    EFI_EVENT  NotifyEvent;
    Status = gBS->CreateEvent (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    DwMmcFixSdxcLastBlockNotify,
                    Instance,
                    &NotifyEvent
                    );
    if (!EFI_ERROR (Status)) {
      gBS->RegisterProtocolNotify (
             &gEfiBlockIoProtocolGuid,
             NotifyEvent,
             &Instance->BlockIoNotifyReg
             );
    }
  }

  DEBUG ((
    DEBUG_INFO,
    "DwMmcHcDxe[%u]: Registered %a host at 0x%08x (mode=%a, FIFO +0x%x)\n",
    Channel,
    IsEmmc ? "eMMC" : "microSD",
    (UINT32)BaseAddress,
    Instance->UseIdmac ? "IDMAC+SMU-bypass" : "PIO",
    Instance->FifoOffset
    ));

  return EFI_SUCCESS;
}

STATIC EFI_GUID  mDwMmc0DeviceGuid = {
  0x5420dc00, 0x805a, 0x4c68, { 0x9d, 0x00, 0x12, 0x20, 0x00, 0x00, 0x00, 0x00 }
};

STATIC EFI_GUID  mDwMmc2DeviceGuid = {
  0x5420dc02, 0x805a, 0x4c68, { 0x9d, 0x02, 0x12, 0x22, 0x00, 0x00, 0x00, 0x02 }
};

EFI_STATUS
EFIAPI
DwMmcHcDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status0;
  EFI_STATUS  Status2;

  Status0 = DwMmcRegisterController (
              FixedPcdGet32 (PcdDwMmc0BaseAddress),
              0,
              TRUE,
              &mDwMmc0DeviceGuid
              );

  Status2 = DwMmcRegisterController (
              FixedPcdGet32 (PcdDwMmc2BaseAddress),
              2,
              FALSE,
              &mDwMmc2DeviceGuid
              );

  if (EFI_ERROR (Status0) && EFI_ERROR (Status2)) {
    return Status0;
  }

  return EFI_SUCCESS;
}
