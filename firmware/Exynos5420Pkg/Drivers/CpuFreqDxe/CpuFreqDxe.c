/** @file
  Raise the Cortex-A15 cluster clock on SM-T805Y (chagalllte, Exynos 5420)
  from S-Boot's 800 MHz to 1200 MHz (1.2 GHz) early in DXE using S2MPS11
  PMIC BUCK2 (VDD_ARM) over HSI2C3 (0x12CD0000, addr 0x66).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

// CMU_CPU (0x10010000)
#define APLL_LOCK          0x10010000U
#define APLL_CON0          0x10010100U
#define CLK_SRC_CPU        0x10010200U
#define CLK_MUX_STAT_CPU   0x10010400U
#define CLK_DIV_CPU0       0x10010500U
#define CLK_DIV_CPU1       0x10010504U
#define CLK_DIV_STAT_CPU0  0x10010600U
#define CLK_DIV_STAT_CPU1  0x10010604U
#define ARM_EMA_CTRL       0x10011008U
#define ARM_WAS_ENABLE     (1u << 12)

// CMU_TOP
#define CLK_SRC_TOP7       0x1002021CU
#define MX_MSPLL_CPU(s)    (((s) >> 12) & 0x3U)
STATIC CONST UINT32  mMsPllCon0[4] = { 0x10020120U, 0x10020128U, 0x10020180U, 0x10020160U };

#define PLL_PMS_MASK       ((0x3FFu << 16) | (0x3Fu << 8) | 0x7u)
#define PLL_M(c)           (((c) >> 16) & 0x3FFU)
#define PLL_P(c)           (((c) >> 8) & 0x3FU)
#define PLL_S(c)           ((c) & 0x7U)
#define PLL_LOCKED         (1u << 29)
#define XTAL_HZ            24000000u

#define MUX_CPU_SEL        (1u << 16)
#define MUX_HPM_SEL        (1u << 20)
#define MUX_CPU_STAT(s)    (((s) >> 16) & 0x7U)
#define MUX_STAT_APLL      1U
#define MUX_STAT_MSPLL     2U

#define CPU_DIV0(Cpud, Atb, PclkDbg, Apll, Arm2) \
  (((Cpud) << 4) | ((Atb) << 16) | ((PclkDbg) << 20) | ((Apll) << 24) | ((Arm2) << 28))

// Target: 1200 MHz (1.2 GHz) — cool & stable without Windows thermal throttling
#define CPU_TARGET_MHZ     1200u
#define TARGET_APLL_PMS    ((200u << 16) | (2u << 8) | 1u)
#define TARGET_DIV_CPU0    CPU_DIV0 (2u, 7u, 7u, 3u, 0u)
#define TARGET_VDD_ARM_UV  1062500u   // ASV group 0 (1037.5 mV) + 25 mV margin
#define DIV_CPU0_MASK      CPU_DIV0 (0x7u, 0x7u, 0x7u, 0x7u, 0x7u)
#define DIV_CPU1_MASK      ((0x7u << 0) | (0x7u << 4))
#define TARGET_DIV_CPU1    ((7u << 0) | (7u << 4))
#define EMA_BASE_UV        950000u

// HSI2C3 -> S2MPS11 PMIC (0x66)
#define EXYNOS5420_GPB2_CON    0x140100A0U
#define EXYNOS5420_GPB2_PUD    0x140100A8U
#define EXYNOS5420_HSI2C3_BASE 0x12CD0000U
#define CMU_CLKGATE_IP_PERIC   0x10020950U
#define HSI2C3_GATE_BIT        BIT13

#define HSI2C_CTL              0x00U
#define HSI2C_FIFO_CTL         0x04U
#define HSI2C_TRAILING_CTL     0x08U
#define HSI2C_INT_ENABLE       0x20U
#define HSI2C_FIFO_STATUS      0x30U
#define HSI2C_TX_DATA          0x34U
#define HSI2C_RX_DATA          0x38U
#define HSI2C_CONF             0x40U
#define HSI2C_AUTO_CONFIG      0x44U
#define HSI2C_TIMEOUT          0x48U
#define HSI2C_TRANS_STATUS     0x50U
#define HSI2C_TIMING_FS1       0x60U
#define HSI2C_TIMING_FS2       0x64U
#define HSI2C_TIMING_FS3       0x68U
#define HSI2C_TIMING_SLA       0x6CU
#define HSI2C_ADDR             0x70U

#define S2MPS11_I2C_ADDR       0x66U
#define S2MPS11_REG_ID         0x00U
#define S2MPS11_REG_B2CTRL2    0x28U  // BUCK2 (VDD_ARM) voltage: 600 mV + reg * 6.25 mV
#define S2MPS11_BUCK2_CODE(uV) ((UINT8)(((uV) - 600000u) / 6250u))

STATIC VOID
HsI2c3Init (VOID)
{
  UINT32 Filter, Temp0, Temp1, Temp2, Div, SclL;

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

STATIC EFI_STATUS
HsI2c3XferMsg (UINT8 Addr, BOOLEAN IsRead, BOOLEAN Stop, UINT8 *Buf, UINTN Len)
{
  UINT32 Ctl, Auto, Fifo, Trans;
  UINTN Index, Waited;

  MmioAnd32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TIMEOUT, ~BIT31);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_CTL, BIT0 | BIT1 | (0x20U << 16) | (0x20U << 4));

  Ctl  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL) & ~(BIT6 | BIT7);
  Ctl |= IsRead ? BIT6 : BIT7;
  Auto = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG) & ~(BIT16 | BIT17 | 0xFFFFU);
  if (IsRead) { Auto |= BIT16; }
  if (Stop)   { Auto |= BIT17; }
  Auto |= (UINT32)Len;

  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_ADDR, ((UINT32)Addr & 0x7FU) << 10);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_CTL, Ctl);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto);
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_AUTO_CONFIG, Auto | BIT31);

  Index = 0;
  Waited = 0;
  if (IsRead) {
    while (Index < Len) {
      if ((MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS) & BIT24) == 0) {
        Buf[Index++] = (UINT8)MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_RX_DATA);
        continue;
      }
      if (Waited++ >= 50000U) { return EFI_TIMEOUT; }
      MicroSecondDelay (1);
    }
    return EFI_SUCCESS;
  }

  while (Index < Len) {
    if ((MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS) & 0x7FU) < 64U) {
      MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TX_DATA, Buf[Index++]);
      continue;
    }
    if (Waited++ >= 50000U) { return EFI_TIMEOUT; }
    MicroSecondDelay (1);
  }

  for (Waited = 0; Waited < 50000U; Waited++) {
    Fifo  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS);
    Trans = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100U) && ((Trans == 0U) || (!Stop && (Trans == 0x20000U)))) {
      return EFI_SUCCESS;
    }
    MicroSecondDelay (1);
  }
  return EFI_TIMEOUT;
}

STATIC EFI_STATUS
S2mps11ReadReg (UINT8 Reg, UINT8 *Val)
{
  EFI_STATUS Status;
  UINT8 Tx = Reg;
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, FALSE, FALSE, &Tx, 1);
  if (EFI_ERROR (Status)) { HsI2c3Init (); return Status; }
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, TRUE, TRUE, Val, 1);
  if (EFI_ERROR (Status)) { HsI2c3Init (); }
  return Status;
}

STATIC EFI_STATUS
S2mps11WriteReg (UINT8 Reg, UINT8 Val)
{
  EFI_STATUS Status;
  UINT8 Tx[2] = { Reg, Val };
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, FALSE, TRUE, Tx, 2);
  if (EFI_ERROR (Status)) { HsI2c3Init (); }
  return Status;
}

STATIC UINT32
PllHz (UINT32 Con)
{
  if (PLL_P (Con) == 0) { return 0; }
  return (UINT32)(((UINT64)XTAL_HZ * PLL_M (Con)) / ((UINT64)PLL_P (Con) << PLL_S (Con)));
}

STATIC EFI_STATUS
WaitMuxStat (UINT32 Want)
{
  UINTN Retry;
  for (Retry = 0; MUX_CPU_STAT (MmioRead32 (CLK_MUX_STAT_CPU)) != Want; Retry++) {
    if (Retry > 100000U) { return EFI_TIMEOUT; }
  }
  return EFI_SUCCESS;
}

STATIC VOID
SetCpuDividers (VOID)
{
  UINTN Retry;
  MmioAndThenOr32 (CLK_DIV_CPU0, ~DIV_CPU0_MASK, TARGET_DIV_CPU0);
  for (Retry = 0; (Retry < 100000U) && ((MmioRead32 (CLK_DIV_STAT_CPU0) & 0x11111111U) != 0); Retry++) {}
  MmioAndThenOr32 (CLK_DIV_CPU1, ~DIV_CPU1_MASK, TARGET_DIV_CPU1);
  for (Retry = 0; (Retry < 100000U) && ((MmioRead32 (CLK_DIV_STAT_CPU1) & 0x111U) != 0); Retry++) {}
}

STATIC EFI_STATUS
SetApll (UINT32 Pms)
{
  UINTN Retry;
  EFI_STATUS Status;

  MmioOr32 (CLK_SRC_CPU, MUX_CPU_SEL | MUX_HPM_SEL);
  Status = WaitMuxStat (MUX_STAT_MSPLL);
  if (EFI_ERROR (Status)) {
    MmioAnd32 (CLK_SRC_CPU, ~(MUX_CPU_SEL | MUX_HPM_SEL));
    return Status;
  }

  MmioWrite32 (APLL_LOCK, PLL_P (Pms) * 250U);
  MmioAndThenOr32 (APLL_CON0, ~PLL_PMS_MASK, Pms);
  for (Retry = 0; (MmioRead32 (APLL_CON0) & PLL_LOCKED) == 0; Retry++) {
    if (Retry > 1000U) { return EFI_TIMEOUT; }
    MicroSecondDelay (10);
  }

  MmioAnd32 (CLK_SRC_CPU, ~(MUX_CPU_SEL | MUX_HPM_SEL));
  return WaitMuxStat (MUX_STAT_APLL);
}

EFI_STATUS
EFIAPI
CpuFreqDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32     Con, MsPll, MsHz;
  UINT8      PmicId = 0, OldCode = 0, NewCode = S2MPS11_BUCK2_CODE (TARGET_VDD_ARM_UV), ReadBack = 0;
  EFI_STATUS Status;

  Con   = MmioRead32 (APLL_CON0);
  MsPll = MX_MSPLL_CPU (MmioRead32 (CLK_SRC_TOP7));
  MsHz  = PllHz (MmioRead32 (mMsPllCon0[MsPll]));

  if ((Con & PLL_PMS_MASK) == TARGET_APLL_PMS) {
    return EFI_SUCCESS;
  }
  if ((MsHz == 0) || ((MmioRead32 (mMsPllCon0[MsPll]) & PLL_LOCKED) == 0) ||
      (MsHz > CPU_TARGET_MHZ * 1000000u)) {
    DEBUG ((DEBUG_ERROR, "CpuFreq: MX_MSPLL_CPU unusable (%u Hz), keeping 800 MHz\n", MsHz));
    return EFI_SUCCESS;
  }

  HsI2c3Init ();
  Status = S2mps11ReadReg (S2MPS11_REG_ID, &PmicId);
  if (EFI_ERROR (Status) || (PmicId == 0) || (PmicId == 0xFF)) {
    DEBUG ((DEBUG_ERROR, "CpuFreq: S2MPS11 probe failed (id=0x%02x, %r), keeping 800 MHz\n", PmicId, Status));
    return EFI_SUCCESS;
  }
  S2mps11ReadReg (S2MPS11_REG_B2CTRL2, &OldCode);
  if (NewCode > OldCode) {
    Status = S2mps11WriteReg (S2MPS11_REG_B2CTRL2, NewCode);
    MicroSecondDelay (1000);
    if (EFI_ERROR (Status) || EFI_ERROR (S2mps11ReadReg (S2MPS11_REG_B2CTRL2, &ReadBack)) || (ReadBack != NewCode)) {
      DEBUG ((DEBUG_ERROR, "CpuFreq: BUCK2 write 0x%02x failed (read 0x%02x), keeping 800 MHz\n", NewCode, ReadBack));
      return EFI_SUCCESS;
    }
  }

  if (TARGET_VDD_ARM_UV > EMA_BASE_UV) {
    MmioAnd32 (ARM_EMA_CTRL, ~ARM_WAS_ENABLE);
  }

  SetCpuDividers ();
  Status = SetApll (TARGET_APLL_PMS);
  DEBUG ((DEBUG_INFO, "CpuFreq: A15 -> %u MHz (S2MPS11 ID=0x%02x BUCK2 0x%02x->0x%02x): %r\n",
          CPU_TARGET_MHZ, PmicId, OldCode, NewCode, Status));
  return EFI_SUCCESS;
}
