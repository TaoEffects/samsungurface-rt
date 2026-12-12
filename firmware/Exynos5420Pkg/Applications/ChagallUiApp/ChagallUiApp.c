/** @file
  ChagallUiApp - Custom AORUS-Style UEFI Easy Mode Dashboard
  for Samsung Galaxy Tab S 8.4 Wi-Fi (SM-T700 / klimtwifi / Exynos 5420).

  Features:
    - Dark obsidian + AORUS orange (#FF6400) card UI rendered via GOP (1280x800)
    - Embedded 64x64 Samsung Exynos 5420 chip logo in top-left header
    - Center hero card: Live Verbose Boot Log Console from LOG_RING (0x40F00000)
    - Live hardware telemetry: CPU Freq (APLL), Mem Freq (BPLL), CPU Voltage
      (S2MPS11 BUCK2 via HSI2C3), CPU Temp (TMU0..3), System/GPU Temp (TMU4)
    - Interactive Boot Sequence (Windows 10 ARM32, postmarketOS, UEFI Shell,
      Reboot, Shutdown) controlled via Vol Up / Vol Down / Home / Power.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <ExynosLogRing.h>

#include "Font8x8.h"
#include "ExynosLogo.h"

// ============================================================================
// Color Palette (AORUS Easy Mode Dark + Orange)
// ============================================================================
#define COL_BG           0x0B0D12U
#define COL_HEADER_BG    0x10131CU
#define COL_CARD_BG      0x141822U
#define COL_CARD_HDR     0x1B2130U
#define COL_CONSOLE_BG   0x07090DU
#define COL_BORDER       0x2A3245U
#define COL_BORDER_DIM   0x1F2534U
#define COL_ORANGE       0xFF6400U
#define COL_ORANGE_HI    0xFF8C2EU
#define COL_ORANGE_DARK  0x4A2008U
#define COL_TEXT_PRI     0xF2F5FAU
#define COL_TEXT_SEC     0x8B96ABU
#define COL_TEXT_LOG     0xCFD8E6U
#define COL_GREEN        0x32D583U
#define COL_CYAN         0x38BDF8U
#define COL_YELLOW       0xFBBF24U
#define COL_RED          0xF43F5EU

// ============================================================================
// Exynos 5420 Hardware Telemetry Registers (all mapped in chagalllteMem.c)
// ============================================================================
#define XTAL_HZ                24000000U
#define APLL_CON0              0x10010100U
#define CLK_DIV_CPU0           0x10010500U
#define BPLL_CON0              0x10030110U

#define PLL_M(c)               (((c) >> 16) & 0x3FFU)
#define PLL_P(c)               (((c) >> 8) & 0x3FU)
#define PLL_S(c)               ((c) & 0x7U)

// TMU base addresses: TMU0..3 = CPU cores, TMU4 = GPU/System
#define TMU0_BASE              0x10060000U
#define TMU1_BASE              0x10064000U
#define TMU2_BASE              0x10068000U
#define TMU3_BASE              0x1006C000U
#define TMU4_BASE              0x100A0000U
#define TMU_REG_TRIMINFO       0x00U
#define TMU_REG_CONTROL        0x20U
#define TMU_REG_CURRENT_TEMP   0x40U

// HSI2C3 -> S2MPS11 PMIC (0x66) for BUCK2 (VDD_ARM)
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
#define S2MPS11_REG_B2CTRL2    0x28U

// ============================================================================
// Offscreen Canvas & Telemetry State
// ============================================================================
typedef struct {
  UINT32                         Width;
  UINT32                         Height;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Fb;
} CANVAS;

#define TEMP_HIST_LEN  60

typedef struct {
  UINT32   CpuMhz;
  UINT32   MemMhz;
  UINT32   VddArmMv;
  BOOLEAN  VddValid;
  INT32    CpuTempC;
  BOOLEAN  CpuTempValid;
  INT32    SysTempC;
  BOOLEAN  SysTempValid;
  UINTN    FsCount;
  UINT32   LogBytes;
  UINT32   EmmcReadMbS;
  BOOLEAN  EmmcReadValid;
  UINT32   EmmcSizeGb;
  UINT32   SdSizeGb;
  BOOLEAN  CoreOn[4];
  INT32    CpuHist[TEMP_HIST_LEN];
  INT32    SysHist[TEMP_HIST_LEN];
  UINTN    HistCount;
} TELEMETRY;

typedef enum {
  BOOT_WIN10 = 0,
  BOOT_RT81,
  BOOT_PMOS,
  BOOT_DIAG,
  BOOT_DIAGV4,
  BOOT_TWRP,
  BOOT_SHELL,
  BOOT_REBOOT,
  BOOT_SHUTDOWN,
  BOOT_ITEM_COUNT
} BOOT_MENU_ITEM;

STATIC CONST CHAR8  *mBootLabels[BOOT_ITEM_COUNT] = {
  "Windows 10 ARM32 (eMMC)",
  "Windows RT 8.1 (microSD P2)",
  "postmarketOS XFCE4 (microSD)",
  "Pre-Boot Diagnostics (J3 check)",
  "FV Diagnostics (DiagBoot v4)",
  "TWRP Recovery",
  "UEFI Shell (Exit UI)",
  "Reboot Device",
  "Shutdown Device"
};

STATIC CONST CHAR8  *mBootSubs[BOOT_ITEM_COUNT] = {
  "\\EFI\\Microsoft\\Boot\\bootarm.efi",
  "\\rt81-bootarm.efi (partition 2, BCD standard)",
  "\\EFI\\pmos\\systemd-bootarm.efi",
  "BootArmTest: CPU/NEON/timer/ACPI/GOP/touch/FAT",
  "FV only - GPIO/MMC/LBA0/FAT/bootarm/memmap",
  "Reboot into TWRP (PMU mode 4)",
  "Return to interactive shell",
  "Cold reset via PMU",
  "Power off via PMU"
};

//
// 019-diag : FILE_GUID de Exynos5420Pkg/Applications/DiagBoot/DiagBoot.inf
// (6d1a6b00-3b00-4e27-9a55-2f77aabb0017) pour le lancement depuis le FV.
//
STATIC EFI_GUID  gDiagBootFvFileGuid = {
  0x6d1a6b00, 0x3b00, 0x4e27, { 0x9a, 0x55, 0x2f, 0x77, 0xaa, 0xbb, 0x00, 0x17 }
};

//
// 019-diag : derniere etape atteinte par LaunchEfiByPath (GPT-6.2 : distinguer
// fichier absent / echec OpenVolume / echec LoadImage / echec StartImage).
//
STATIC CHAR8  mLaunchStage[64];

// ============================================================================
// 2D Drawing Primitives
// ============================================================================
STATIC inline
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
MakePixel (
  IN UINT32  Rgb
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px;

  Px.Red      = (UINT8)((Rgb >> 16) & 0xFFU);
  Px.Green    = (UINT8)((Rgb >> 8) & 0xFFU);
  Px.Blue     = (UINT8)(Rgb & 0xFFU);
  Px.Reserved = 0;
  return Px;
}

STATIC
VOID
FillRect (
  IN CANVAS  *C,
  IN INT32   X,
  IN INT32   Y,
  IN INT32   W,
  IN INT32   H,
  IN UINT32  Rgb
  )
{
  INT32                          Row;
  INT32                          Col;
  INT32                          X0;
  INT32                          Y0;
  INT32                          X1;
  INT32                          Y1;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Line;

  X0 = (X < 0) ? 0 : X;
  Y0 = (Y < 0) ? 0 : Y;
  X1 = X + W;
  Y1 = Y + H;
  if (X1 > (INT32)C->Width) {
    X1 = (INT32)C->Width;
  }

  if (Y1 > (INT32)C->Height) {
    Y1 = (INT32)C->Height;
  }

  if ((X0 >= X1) || (Y0 >= Y1)) {
    return;
  }

  Px = MakePixel (Rgb);
  for (Row = Y0; Row < Y1; Row++) {
    Line = &C->Fb[(UINTN)Row * C->Width + (UINTN)X0];
    for (Col = X0; Col < X1; Col++) {
      *Line++ = Px;
    }
  }
}

STATIC
VOID
DrawRectOutline (
  IN CANVAS  *C,
  IN INT32   X,
  IN INT32   Y,
  IN INT32   W,
  IN INT32   H,
  IN UINT32  Rgb
  )
{
  FillRect (C, X, Y, W, 1, Rgb);
  FillRect (C, X, Y + H - 1, W, 1, Rgb);
  FillRect (C, X, Y, 1, H, Rgb);
  FillRect (C, X + W - 1, Y, 1, H, Rgb);
}

STATIC
VOID
DrawChar (
  IN CANVAS  *C,
  IN INT32   X,
  IN INT32   Y,
  IN CHAR8   Ch,
  IN UINT32  Rgb,
  IN INT32   Scale
  )
{
  UINT8                          Idx;
  INT32                          Row;
  INT32                          Col;
  UINT8                          Bits;
  INT32                          Sy;
  INT32                          Sx;
  INT32                          PxX;
  INT32                          PxY;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px;

  if ((Ch < 32) || (Ch > 126)) {
    Ch = '?';
  }

  Idx = (UINT8)(Ch - 32);
  Px  = MakePixel (Rgb);

  for (Row = 0; Row < 8; Row++) {
    Bits = mFont8x8[Idx][Row];
    if (Bits == 0) {
      continue;
    }

    for (Col = 0; Col < 8; Col++) {
      if ((Bits & (0x80U >> Col)) != 0) {
        for (Sy = 0; Sy < Scale; Sy++) {
          PxY = Y + Row * Scale + Sy;
          if ((PxY < 0) || (PxY >= (INT32)C->Height)) {
            continue;
          }

          for (Sx = 0; Sx < Scale; Sx++) {
            PxX = X + Col * Scale + Sx;
            if ((PxX >= 0) && (PxX < (INT32)C->Width)) {
              C->Fb[(UINTN)PxY * C->Width + (UINTN)PxX] = Px;
            }
          }
        }
      }
    }
  }
}

STATIC
VOID
DrawText (
  IN CANVAS       *C,
  IN INT32        X,
  IN INT32        Y,
  IN CONST CHAR8  *Str,
  IN UINT32       Rgb,
  IN INT32        Scale
  )
{
  INT32  CurX;

  CurX = X;
  while (*Str != '\0') {
    DrawChar (C, CurX, Y, *Str++, Rgb, Scale);
    CurX += 8 * Scale;
  }
}

STATIC
VOID
DrawLogText (
  IN CANVAS       *C,
  IN INT32        X,
  IN INT32        Y,
  IN CONST CHAR8  *Str,
  IN UINT32       Rgb,
  IN INT32        Scale
  )
{
  INT32  CurX;

  CurX = X;
  while (*Str != '\0') {
    DrawChar (C, CurX, Y, *Str++, Rgb, Scale);
    CurX += 8 * Scale;
  }
}

STATIC
VOID
DrawLogo (
  IN CANVAS  *C,
  IN INT32   X,
  IN INT32   Y
  )
{
  INT32  Row;
  INT32  Col;
  INT32  Dx;
  INT32  Dy;

  for (Row = 0; Row < EXYNOS_LOGO_HEIGHT; Row++) {
    Dy = Y + Row;
    if ((Dy < 0) || (Dy >= (INT32)C->Height)) {
      continue;
    }

    for (Col = 0; Col < EXYNOS_LOGO_WIDTH; Col++) {
      Dx = X + Col;
      if ((Dx >= 0) && (Dx < (INT32)C->Width)) {
        C->Fb[(UINTN)Dy * C->Width + (UINTN)Dx] =
          MakePixel (mExynosLogoPixels[Row * EXYNOS_LOGO_WIDTH + Col]);
      }
    }
  }
}

STATIC
VOID
DrawCard (
  IN CANVAS       *C,
  IN INT32        X,
  IN INT32        Y,
  IN INT32        W,
  IN INT32        H,
  IN CONST CHAR8  *Title,
  IN BOOLEAN      AccentHeader
  )
{
  FillRect (C, X, Y, W, H, COL_CARD_BG);
  FillRect (C, X, Y, W, 28, COL_CARD_HDR);
  FillRect (C, X, Y, 4, 28, AccentHeader ? COL_ORANGE : COL_ORANGE_HI);
  DrawRectOutline (C, X, Y, W, H, AccentHeader ? COL_ORANGE : COL_BORDER);
  FillRect (C, X + 1, Y + 28, W - 2, 1, COL_BORDER);
  DrawText (C, X + 12, Y + 10, Title, COL_TEXT_PRI, 1);
}

STATIC
VOID
DrawLine (
  IN CANVAS  *C,
  IN INT32   X0,
  IN INT32   Y0,
  IN INT32   X1,
  IN INT32   Y1,
  IN UINT32  Rgb
  )
{
  INT32                          Dx;
  INT32                          Dy;
  INT32                          Sx;
  INT32                          Sy;
  INT32                          Err;
  INT32                          E2;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px;

  Px  = MakePixel (Rgb);
  Dx  = (X1 > X0) ? (X1 - X0) : (X0 - X1);
  Dy  = (Y1 > Y0) ? (Y1 - Y0) : (Y0 - Y1);
  Sx  = (X0 < X1) ? 1 : -1;
  Sy  = (Y0 < Y1) ? 1 : -1;
  Err = Dx - Dy;

  while (TRUE) {
    if ((X0 >= 0) && (X0 < (INT32)C->Width) && (Y0 >= 0) && (Y0 < (INT32)C->Height)) {
      C->Fb[(UINTN)Y0 * C->Width + (UINTN)X0] = Px;
    }

    if ((X0 == X1) && (Y0 == Y1)) {
      break;
    }

    E2 = Err * 2;
    if (E2 > -Dy) {
      Err -= Dy;
      X0  += Sx;
    }

    if (E2 < Dx) {
      Err += Dx;
      Y0  += Sy;
    }
  }
}

STATIC
VOID
DrawTempGraph (
  IN CANVAS       *C,
  IN INT32        X,
  IN INT32        Y,
  IN INT32        W,
  IN INT32        H,
  IN CONST CHAR8  *Label,
  IN CONST CHAR8  *ValStr,
  IN CONST INT32  *Hist,
  IN UINTN        Count,
  IN UINT32       LineCol,
  IN UINT32       FillCol
  )
{
  INT32  Gx;
  INT32  Gy;
  INT32  Gw;
  INT32  Gh;
  INT32  GridY;
  UINTN  Idx;
  INT32  PrevX;
  INT32  PrevY;
  INT32  CurX;
  INT32  CurY;
  INT32  Val;

  DrawText (C, X, Y, Label, COL_TEXT_SEC, 1);
  DrawText (C, X + W - (INT32)(AsciiStrLen (ValStr) * 8), Y, ValStr, LineCol, 1);

  Gx = X;
  Gy = Y + 14;
  Gw = W;
  Gh = H - 14;

  FillRect (C, Gx, Gy, Gw, Gh, COL_CONSOLE_BG);
  DrawRectOutline (C, Gx, Gy, Gw, Gh, COL_BORDER_DIM);

  // Subtle horizontal grid lines (25%, 50%, 75%)
  for (Idx = 1; Idx <= 3; Idx++) {
    GridY = Gy + (INT32)((Gh * Idx) / 4);
    FillRect (C, Gx + 1, GridY, Gw - 2, 1, 0x161C28U);
  }

  if (Count < 2) {
    return;
  }

  PrevX = 0;
  PrevY = 0;
  for (Idx = 0; Idx < Count; Idx++) {
    Val = Hist[Idx];
    if (Val < 20) {
      Val = 20;
    }

    if (Val > 100) {
      Val = 100;
    }

    CurX = Gx + 2 + (INT32)(((Gw - 4) * (INT32)Idx) / (TEMP_HIST_LEN - 1));
    CurY = Gy + Gh - 2 - (INT32)(((Gh - 4) * (Val - 20)) / 80);

    // Vertical translucent-style area fill column
    if (CurY < Gy + Gh - 2) {
      FillRect (C, CurX, CurY + 1, 4, (Gy + Gh - 2) - CurY, FillCol);
    }

    if (Idx > 0) {
      DrawLine (C, PrevX, PrevY, CurX, CurY, LineCol);
      DrawLine (C, PrevX, PrevY + 1, CurX, CurY + 1, LineCol);
    }

    PrevX = CurX;
    PrevY = CurY;
  }
}

// ============================================================================
// Live Hardware Telemetry Readers
// ============================================================================
STATIC
UINT32
PllMhz (
  IN UINT32  Con
  )
{
  UINT32  M;
  UINT32  P;
  UINT32  S;

  M = PLL_M (Con);
  P = PLL_P (Con);
  S = PLL_S (Con);
  if ((P == 0U) || (M == 0U)) {
    return 0U;
  }

  return (UINT32)(((UINT64)XTAL_HZ * M) / ((UINT64)P << S) / 1000000ULL);
}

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
  MmioWrite32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_CTL, BIT0 | BIT1 | (0x20U << 16) | (0x20U << 4));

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

      if (Waited++ >= 20000U) {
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

    if (Waited++ >= 20000U) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  for (Waited = 0; Waited < 20000U; Waited++) {
    Fifo  = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_FIFO_STATUS);
    Trans = MmioRead32 (EXYNOS5420_HSI2C3_BASE + HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100U) && ((Trans == 0U) || (!Stop && (Trans == 0x20000U)))) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (1);
  }

  return EFI_TIMEOUT;
}

STATIC
BOOLEAN
ReadVddArmMv (
  OUT UINT32  *OutMv
  )
{
  UINT8       Reg;
  UINT8       Val;
  EFI_STATUS  Status;

  Reg    = S2MPS11_REG_B2CTRL2;
  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, FALSE, FALSE, &Reg, 1);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  Status = HsI2c3XferMsg (S2MPS11_I2C_ADDR, TRUE, TRUE, &Val, 1);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  // S2MPS11 BUCK2: 600 mV + Val * 6.25 mV
  *OutMv = 600U + (((UINT32)Val * 625U) / 100U);
  return TRUE;
}

STATIC
VOID
TmuEnableAll (
  VOID
  )
{
  CONST UINT32  Tmus[5] = { TMU0_BASE, TMU1_BASE, TMU2_BASE, TMU3_BASE, TMU4_BASE };
  UINTN         Idx;

  for (Idx = 0; Idx < 5; Idx++) {
    MmioOr32 (Tmus[Idx] + TMU_REG_CONTROL, BIT0);
  }
}

STATIC
BOOLEAN
ReadTmuTempC (
  IN  UINT32  TmuBase,
  OUT INT32   *OutC
  )
{
  UINT32  Trim;
  UINT32  Cur;
  INT32   Efuse25;
  INT32   Code;
  INT32   TempC;

  Trim    = MmioRead32 (TmuBase + TMU_REG_TRIMINFO);
  Cur     = MmioRead32 (TmuBase + TMU_REG_CURRENT_TEMP);
  Efuse25 = (INT32)(Trim & 0xFFU);
  Code    = (INT32)(Cur & 0xFFU);

  if (Code == 0) {
    return FALSE;
  }

  if ((Efuse25 < 10) || (Efuse25 > 100)) {
    Efuse25 = 55;
  }

  TempC = Code - Efuse25 + 25;
  if ((TempC < -10) || (TempC > 125)) {
    return FALSE;
  }

  *OutC = TempC;
  return TRUE;
}

STATIC
VOID
MeasureEmmcReadSpeed (
  IN OUT TELEMETRY  *T
  )
{
  EFI_STATUS             Status;
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Idx;
  EFI_BLOCK_IO_PROTOCOL  *BlkIo;
  EFI_DEVICE_PATH_PROTOCOL *Dp;
  CHAR16                 *DpText;
  VOID                   *Buf;
  UINTN                  Bytes;
  UINT64                 StartTick;
  UINT64                 EndTick;
  UINT64                 ElapsedNs;

  T->EmmcReadValid = FALSE;
  T->EmmcReadMbS   = 0;
  T->EmmcSizeGb    = 0;
  T->SdSizeGb      = 0;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiBlockIoProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (EFI_ERROR (Status)) {
    return;
  }

  // Read 1 MiB sequentially from internal eMMC (DW_MMC0, read-only)
  Bytes = 1024U * 1024U;
  Buf   = AllocatePool (Bytes);
  if (Buf == NULL) {
    FreePool (Handles);
    return;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo))) {
      continue;
    }

    if ((BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent || BlkIo->Media->LogicalPartition) {
      continue;
    }

    // Identify internal eMMC (DW_MMC0 = 5420DC00) and microSD (DW_MMC2 = 5420DC02)
    Dp = DevicePathFromHandle (Handles[Idx]);
    if (Dp != NULL) {
      DpText = ConvertDevicePathToText (Dp, TRUE, TRUE);
      if (DpText != NULL) {
        BOOLEAN IsEmmc = (StrStr (DpText, L"5420DC00") != NULL);
        BOOLEAN IsSd   = (StrStr (DpText, L"5420DC02") != NULL);
        UINT64  TotalBytes;
        FreePool (DpText);

        TotalBytes = ((UINT64)BlkIo->Media->LastBlock + 1ULL) * (UINT64)BlkIo->Media->BlockSize;
        if (IsSd) {
          T->SdSizeGb = (UINT32)(TotalBytes / 1000000000ULL);
          continue;
        }

        if (IsEmmc) {
          T->EmmcSizeGb = (UINT32)(TotalBytes / 1000000000ULL);
        } else if (BlkIo->Media->RemovableMedia) {
          continue;
        }
      }
    }

    if (T->EmmcReadValid) {
      continue;
    }

    if ((BlkIo->Media->BlockSize == 0U) || ((Bytes % BlkIo->Media->BlockSize) != 0U)) {
      continue;
    }

    StartTick = GetPerformanceCounter ();
    Status    = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, Bytes, Buf);
    EndTick   = GetPerformanceCounter ();
    if (!EFI_ERROR (Status)) {
      ElapsedNs = GetTimeInNanoSecond (EndTick - StartTick);
      if (ElapsedNs > 0ULL) {
        T->EmmcReadMbS   = (UINT32)(((UINT64)Bytes * 1000ULL) / ElapsedNs);
        T->EmmcReadValid = TRUE;
      }
    }
  }

  FreePool (Buf);
  FreePool (Handles);
}

STATIC
VOID
SampleTelemetry (
  IN OUT TELEMETRY  *T
  )
{
  UINT32        Apll;
  UINT32        Bpll;
  UINT32        Div0;
  UINT32        Arm2Div;
  INT32         Temp;
  INT32         MaxCpu;
  UINTN         Idx;
  EFI_HANDLE    *Handles;
  EFI_STATUS    Status;
  CONST UINT32  CpuTmus[4] = { TMU0_BASE, TMU1_BASE, TMU2_BASE, TMU3_BASE };

  Apll      = MmioRead32 (APLL_CON0);
  Div0      = MmioRead32 (CLK_DIV_CPU0);
  Arm2Div   = ((Div0 >> 28) & 0x7U) + 1U;
  T->CpuMhz = PllMhz (Apll) / Arm2Div;

  Bpll      = MmioRead32 (BPLL_CON0);
  T->MemMhz = PllMhz (Bpll);

  T->VddValid = ReadVddArmMv (&T->VddArmMv);

  MaxCpu          = -100;
  T->CpuTempValid = FALSE;
  for (Idx = 0; Idx < 4; Idx++) {
    if (ReadTmuTempC (CpuTmus[Idx], &Temp)) {
      if (!T->CpuTempValid || (Temp > MaxCpu)) {
        MaxCpu          = Temp;
        T->CpuTempValid = TRUE;
      }
    }
  }

  T->CpuTempC     = MaxCpu;
  T->SysTempValid = ReadTmuTempC (TMU4_BASE, &T->SysTempC);

  // Exynos 5420 PMU ARM_CORE0..3_STATUS (0x10042004 + core * 0x80)
  for (Idx = 0; Idx < 4; Idx++) {
    T->CoreOn[Idx] = ((MmioRead32 (0x10042004U + (UINT32)Idx * 0x80U) & 0x3U) == 0x3U);
  }

  // Append to rolling temperature history for live graphs
  if (T->HistCount < TEMP_HIST_LEN) {
    T->CpuHist[T->HistCount] = T->CpuTempValid ? T->CpuTempC : 20;
    T->SysHist[T->HistCount] = T->SysTempValid ? T->SysTempC : 20;
    T->HistCount++;
  } else {
    CopyMem (&T->CpuHist[0], &T->CpuHist[1], sizeof (INT32) * (TEMP_HIST_LEN - 1));
    CopyMem (&T->SysHist[0], &T->SysHist[1], sizeof (INT32) * (TEMP_HIST_LEN - 1));
    T->CpuHist[TEMP_HIST_LEN - 1] = T->CpuTempValid ? T->CpuTempC : 20;
    T->SysHist[TEMP_HIST_LEN - 1] = T->SysTempValid ? T->SysTempC : 20;
  }

  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiSimpleFileSystemProtocolGuid,
                   NULL,
                   &T->FsCount,
                   &Handles
                   );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    FreePool (Handles);
  } else {
    T->FsCount = 0;
  }

  if (LOG_RING->Magic == LOG_RING_MAGIC) {
    T->LogBytes = LOG_RING->Head;
  }
}

// ============================================================================
// Center Hero Card: Live Verbose Boot Log Console (from LOG_RING 0x40F00000)
// ============================================================================
#define CONSOLE_MAX_COLS   68
#define CONSOLE_MAX_LINES  48

STATIC
VOID
RenderLogConsole (
  IN CANVAS  *C,
  IN INT32   X,
  IN INT32   Y,
  IN INT32   W,
  IN INT32   H
  )
{
  CHAR8                     Lines[CONSOLE_MAX_LINES][CONSOLE_MAX_COLS + 1];
  UINTN                     LineCount;
  UINTN                     CurCol;
  UINT32                    Head;
  UINT32                    Start;
  UINT32                    Pos;
  UINT32                    Avail;
  UINT8                     Ch;
  UINTN                     Idx;
  INT32                     DrawY;
  UINT32                    Color;
  CHAR8                     StatusBuf[80];
  volatile EXYNOS_LOG_RING  *Ring;

  DrawCard (C, X, Y, W, H, "VERBOSE BOOT LOG CONSOLE  [0x40F00000 LIVE]", TRUE);

  // Inner dark terminal well
  FillRect (C, X + 8, Y + 36, W - 16, H - 64, COL_CONSOLE_BG);
  DrawRectOutline (C, X + 8, Y + 36, W - 16, H - 64, COL_BORDER_DIM);

  Ring = LOG_RING;
  if ((Ring->Magic != LOG_RING_MAGIC) || (Ring->Head == 0U)) {
    DrawText (C, X + 18, Y + 52, "LOG_RING @ 0x40F00000: waiting for UEFI debug output...", COL_TEXT_SEC, 1);
    return;
  }

  Head  = Ring->Head;
  Avail = (Head > 8192U) ? 8192U : Head;
  Start = Head - Avail;

  ZeroMem (Lines, sizeof (Lines));
  LineCount = 0;
  CurCol    = 0;

  for (Pos = Start; Pos < Head; Pos++) {
    Ch = Ring->Data[Pos % LOG_RING_DATA_SIZE];
    if (Ch == 0x1BU) {
      // Skip ANSI CSI escape sequence (ESC [ ... <letter>)
      if ((Pos + 1U < Head) && (Ring->Data[(Pos + 1U) % LOG_RING_DATA_SIZE] == '[')) {
        Pos += 2U;
        while (Pos < Head) {
          UINT8  EscCh;
          EscCh = Ring->Data[Pos % LOG_RING_DATA_SIZE];
          if (((EscCh >= 'A') && (EscCh <= 'Z')) || ((EscCh >= 'a') && (EscCh <= 'z'))) {
            break;
          }
          Pos++;
        }
      }
      continue;
    }

    if (Ch == '\r') {
      continue;
    }

    if ((Ch == '\n') || (CurCol >= CONSOLE_MAX_COLS)) {
      Lines[LineCount][CurCol] = '\0';
      if (LineCount + 1 < CONSOLE_MAX_LINES) {
        LineCount++;
      } else {
        CopyMem (&Lines[0][0], &Lines[1][0], sizeof (Lines[0]) * (CONSOLE_MAX_LINES - 1));
        ZeroMem (&Lines[CONSOLE_MAX_LINES - 1][0], sizeof (Lines[0]));
      }

      CurCol = 0;
      if (Ch == '\n') {
        continue;
      }
    }

    if ((Ch >= 32) && (Ch <= 126)) {
      Lines[LineCount][CurCol++] = (CHAR8)Ch;
    }
  }

  Lines[LineCount][CurCol] = '\0';
  if (CurCol > 0) {
    LineCount++;
  }

  DrawY = Y + 44;
  for (Idx = 0; Idx < LineCount; Idx++) {
    if (DrawY + 10 > Y + H - 30) {
      break;
    }

    Color = COL_TEXT_LOG;
    if ((AsciiStrStr (Lines[Idx], "ERROR") != NULL) ||
        (AsciiStrStr (Lines[Idx], "FAIL") != NULL) ||
        (AsciiStrStr (Lines[Idx], "ASSERT") != NULL))
    {
      Color = COL_RED;
    } else if ((AsciiStrStr (Lines[Idx], "Dxe:") != NULL) ||
               (AsciiStrStr (Lines[Idx], "SimpleFb") != NULL) ||
               (AsciiStrStr (Lines[Idx], "CpuFreq") != NULL) ||
               (AsciiStrStr (Lines[Idx], "Keypad") != NULL))
    {
      Color = COL_ORANGE_HI;
    } else if (AsciiStrStr (Lines[Idx], "SUCCESS") != NULL) {
      Color = COL_GREEN;
    }

    DrawLogText (C, X + 16, DrawY, Lines[Idx], Color, 1);
    DrawY += 11;
  }

  AsciiSPrint (
    StatusBuf,
    sizeof (StatusBuf),
    "RING HEAD: %u BYTES  |  AUTO-SCROLL: ON  |  LIVE",
    Head
    );
  DrawText (C, X + 14, Y + H - 20, StatusBuf, COL_ORANGE_HI, 1);
}

// ============================================================================
// Full Frame Render (1280 x 800)
// ============================================================================
STATIC
VOID
RenderDashboard (
  IN CANVAS          *C,
  IN CONST TELEMETRY *T,
  IN BOOT_MENU_ITEM  Selected,
  IN CONST CHAR8     *BannerMsg
  )
{
  CHAR8     Buf[64];
  EFI_TIME  Now;
  INT32     Idx;
  INT32     RowY;
  UINT32    TempCol;

  // 1. Background
  FillRect (C, 0, 0, (INT32)C->Width, (INT32)C->Height, COL_BG);

  // 2. Top Header Bar (y = 0..80)
  FillRect (C, 0, 0, (INT32)C->Width, 80, COL_HEADER_BG);
  FillRect (C, 0, 78, (INT32)C->Width, 2, COL_ORANGE);

  // Embedded Samsung Exynos 5420 logo (top-left)
  DrawRectOutline (C, 15, 7, EXYNOS_LOGO_WIDTH + 2, EXYNOS_LOGO_HEIGHT + 2, COL_ORANGE);
  DrawLogo (C, 16, 8);

  DrawText (C, 94, 16, "SAMSUNG EXYNOS 5420", COL_TEXT_PRI, 2);
  DrawText (C, 412, 16, "UEFI", COL_ORANGE, 2);
  DrawText (C, 94, 48, "GALAXY TAB S 8.4 WI-FI (SM-T700 / KLIMTWIFI)  |  EASY MODE", COL_TEXT_SEC, 1);

  // Right side of header: RTC clock + badge
  if (!EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    AsciiSPrint (
      Buf,
      sizeof (Buf),
      "%04u-%02u-%02u  %02u:%02u:%02u",
      Now.Year,
      Now.Month,
      Now.Day,
      Now.Hour,
      Now.Minute,
      Now.Second
      );
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "EDK2 ARM32  v0.1");
  }

  DrawText (C, (INT32)C->Width - 220, 22, Buf, COL_TEXT_PRI, 1);
  FillRect (C, (INT32)C->Width - 220, 42, 196, 22, COL_ORANGE_DARK);
  DrawRectOutline (C, (INT32)C->Width - 220, 42, 196, 22, COL_ORANGE);
  DrawText (C, (INT32)C->Width - 208, 49, "QUAD-CORE CORTEX-A15", COL_ORANGE_HI, 1);

  // 3. Left Column (x = 16..340, w = 324)
  // Card 1: INFORMATION
  DrawCard (C, 16, 92, 324, 154, "INFORMATION", FALSE);
  DrawText (C, 28, 128, "MODEL", COL_TEXT_SEC, 1);
  DrawText (C, 124, 128, "SM-T700 (klimtwifi)", COL_TEXT_PRI, 1);
  DrawText (C, 28, 148, "PROCESSOR", COL_TEXT_SEC, 1);
  DrawText (C, 124, 148, "Exynos 5420 ARMv7", COL_TEXT_PRI, 1);
  DrawText (C, 28, 168, "FIRMWARE", COL_TEXT_SEC, 1);
  DrawText (C, 124, 168, "EDK2-klimtwifi 0.1 (chagalllte fork)", COL_ORANGE_HI, 1);
  DrawText (C, 28, 188, "MEMORY", COL_TEXT_SEC, 1);
  DrawText (C, 124, 188, "3072 MB LPDDR3", COL_TEXT_PRI, 1);
  DrawText (C, 28, 208, "DISPLAY", COL_TEXT_SEC, 1);
  DrawText (C, 124, 208, "1600x2560 SuperAMOLED", COL_TEXT_PRI, 1);
  DrawText (C, 28, 228, "VOLUMES", COL_TEXT_SEC, 1);
  AsciiSPrint (Buf, sizeof (Buf), "%u FAT/EFI Mounted", (UINT32)T->FsCount);
  DrawText (C, 124, 228, Buf, COL_GREEN, 1);

  // Card 2: LIVE HARDWARE TELEMETRY
  DrawCard (C, 16, 256, 324, 304, "HARDWARE MONITOR", TRUE);

  DrawText (C, 28, 292, "CPU FREQUENCY", COL_TEXT_SEC, 1);
  AsciiSPrint (Buf, sizeof (Buf), "%u MHz", T->CpuMhz);
  DrawText (C, 28, 306, Buf, COL_ORANGE_HI, 2);

  // 2x2 CPU Cores bars (CPU0..CPU3)
  for (Idx = 0; Idx < 4; Idx++) {
    INT32   Cx;
    INT32   Cy;
    UINT32  CorePct;
    INT32   FillW;

    Cx      = 28 + (Idx % 2) * 154;
    Cy      = 334 + (Idx / 2) * 28;
    CorePct = T->CoreOn[Idx] ? ((T->CpuMhz * 100U) / 1900U) : 0U;
    if (CorePct > 100U) {
      CorePct = 100U;
    }

    AsciiSPrint (
      Buf,
      sizeof (Buf),
      "cpu%d %u.%02uG",
      Idx,
      T->CoreOn[Idx] ? (T->CpuMhz / 1000U) : 0U,
      T->CoreOn[Idx] ? ((T->CpuMhz % 1000U) / 10U) : 0U
      );
    DrawText (C, Cx, Cy, Buf, COL_TEXT_LOG, 1);

    AsciiSPrint (Buf, sizeof (Buf), "%u%%", CorePct);
    DrawText (C, Cx + 144 - (INT32)(AsciiStrLen (Buf) * 8), Cy, Buf, T->CoreOn[Idx] ? COL_CYAN : COL_TEXT_SEC, 1);

    FillRect (C, Cx, Cy + 12, 144, 6, 0x1D2533U);
    FillW = (INT32)((144 * (INT32)CorePct) / 100);
    if (FillW > 0) {
      FillRect (C, Cx, Cy + 12, FillW, 6, COL_CYAN);
    }
  }

  DrawText (C, 28, 396, "CPU TEMP", COL_TEXT_SEC, 1);
  if (T->CpuTempValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%d C", T->CpuTempC);
    TempCol = (T->CpuTempC >= 70) ? COL_RED : ((T->CpuTempC >= 55) ? COL_YELLOW : COL_GREEN);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
    TempCol = COL_TEXT_SEC;
  }

  DrawText (C, 28, 410, Buf, TempCol, 2);

  DrawText (C, 182, 396, "GPU TEMP", COL_TEXT_SEC, 1);
  if (T->SysTempValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%d C", T->SysTempC);
    TempCol = (T->SysTempC >= 70) ? COL_RED : ((T->SysTempC >= 55) ? COL_YELLOW : COL_GREEN);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
    TempCol = COL_TEXT_SEC;
  }

  DrawText (C, 182, 410, Buf, TempCol, 2);

  DrawText (C, 28, 444, "CPU VOLTAGE (VDD_ARM)", COL_TEXT_SEC, 1);
  if (T->VddValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%u.%03u V", T->VddArmMv / 1000U, T->VddArmMv % 1000U);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
  }

  DrawText (C, 28, 458, Buf, COL_GREEN, 1);

  DrawText (C, 28, 480, "MEMORY FREQUENCY (LPDDR3)", COL_TEXT_SEC, 1);
  if (T->MemMhz > 0U) {
    AsciiSPrint (Buf, sizeof (Buf), "%u MHz (%u MT/s)", T->MemMhz, T->MemMhz * 2U);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
  }

  DrawText (C, 28, 494, Buf, COL_CYAN, 1);

  DrawText (C, 28, 516, "INTERNAL eMMC READ", COL_TEXT_SEC, 1);
  if (T->EmmcReadValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%u MB/s (Read-Only Safe)", T->EmmcReadMbS);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
  }

  DrawText (C, 28, 530, Buf, COL_ORANGE_HI, 1);

  // Card 3: STORAGE & INTERFACES
  DrawCard (C, 16, 570, 324, 154, "STORAGE & BUS", FALSE);
  DrawText (C, 28, 606, "eMMC  [DW_MMC0]", COL_TEXT_SEC, 1);
  if (T->EmmcSizeGb > 0U) {
    AsciiSPrint (Buf, sizeof (Buf), "  Samsung MBG4GC (%u GB)", T->EmmcSizeGb);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "  Samsung MBG4GC eMMC 5.0");
  }

  DrawText (C, 28, 620, Buf, COL_TEXT_PRI, 1);
  DrawText (C, 28, 642, "SD    [DW_MMC2]", COL_TEXT_SEC, 1);
  if (T->SdSizeGb > 0U) {
    AsciiSPrint (Buf, sizeof (Buf), "  microSDXC Card (%u GB)", T->SdSizeGb);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "  No microSD Detected");
  }

  DrawText (C, 28, 656, Buf, COL_TEXT_PRI, 1);
  DrawText (C, 28, 678, "USB   [DWC3 DRD0]", COL_TEXT_SEC, 1);
  DrawText (C, 28, 692, "  1209:0001 UsbLogDxe Live", COL_GREEN, 1);

  // 4. Center Hero Card (x = 352..928, w = 576, y = 92..724)
  RenderLogConsole (C, 352, 92, 432, 632);   // portrait 800x1280: fits fully

  // 5. Right Column (x = 940..1264, w = 324)
  // Card 4: LIVE THERMAL GRAPHS (PredatorSense-style)
  DrawCard (C, 380, 836, 324, 248, "PERFORMANCE GAUGES", FALSE);

  if (T->CpuTempValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%d C", T->CpuTempC);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
  }

  DrawTempGraph (
    C,
    394,
    874,
    296,
    94,
    "CPU TEMP",
    Buf,
    T->CpuHist,
    T->HistCount,
    COL_RED,
    0x3A0D18U
    );

  if (T->SysTempValid) {
    AsciiSPrint (Buf, sizeof (Buf), "%d C", T->SysTempC);
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "N/A");
  }

  DrawTempGraph (
    C,
    394,
    980,
    296,
    94,
    "GPU TEMP",
    Buf,
    T->SysHist,
    T->HistCount,
    COL_CYAN,
    0x0C2A3DU
    );

  // Card 5: BOOT SEQUENCE (Interactive)
  DrawCard (C, 16, 836, 324, 372, "BOOT SEQUENCE", TRUE);
  for (Idx = 0; Idx < BOOT_ITEM_COUNT; Idx++) {
    RowY = 874 + Idx * 54;
    if ((BOOT_MENU_ITEM)Idx == Selected) {
      FillRect (C, 26, RowY, 304, 46, COL_ORANGE_DARK);
      FillRect (C, 26, RowY, 5, 46, COL_ORANGE);
      DrawRectOutline (C, 26, RowY, 304, 46, COL_ORANGE);
      DrawText (C, 40, RowY + 8, mBootLabels[Idx], COL_TEXT_PRI, 1);
      DrawText (C, 40, RowY + 26, mBootSubs[Idx], COL_ORANGE_HI, 1);
    } else {
      FillRect (C, 26, RowY, 304, 46, 0x10141DU);
      DrawRectOutline (C, 26, RowY, 304, 46, COL_BORDER_DIM);
      DrawText (C, 40, RowY + 8, mBootLabels[Idx], COL_TEXT_LOG, 1);
      DrawText (C, 40, RowY + 26, mBootSubs[Idx], COL_TEXT_SEC, 1);
    }
  }

  // 6. Bottom Action Bar (y = 736..788)
  FillRect (C, 16, 736, (INT32)C->Width - 32, 48, COL_HEADER_BG);
  DrawRectOutline (C, 16, 736, (INT32)C->Width - 32, 48, COL_BORDER);
  if ((BannerMsg != NULL) && (BannerMsg[0] != '\0')) {
    DrawText (C, 32, 756, BannerMsg, COL_ORANGE_HI, 1);
  } else {
    DrawText (C, 32, 756, "[VOL UP/DN] SELECT   [HOME/ENTER] BOOT   [POWER/ESC] EXIT TO SHELL", COL_TEXT_PRI, 1);
  }

  DrawText (C, (INT32)C->Width - 260, 756, "EXYNOS 5420  |  SM-T700", COL_ORANGE_HI, 1);
}

// ============================================================================
// Boot Launcher Helper (searches all SimpleFileSystem volumes)
// ============================================================================
STATIC
EFI_STATUS
LaunchEfiByPath (
  IN EFI_HANDLE    ParentImage,
  IN CONST CHAR16  *FilePath
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            Idx;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_DEVICE_PATH_PROTOCOL         *DevPath;
  EFI_HANDLE                       ChildImage;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiSimpleFileSystemProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (EFI_ERROR (Status)) {
    AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "SFS locate=%r", Status);
    return Status;
  }

  AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "SFS vols=%d", (UINT32) Count);
  Status = EFI_NOT_FOUND;
  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
      continue;
    }

    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }

    if (!EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)FilePath, EFI_FILE_MODE_READ, 0))) {
      File->Close (File);
      Root->Close (Root);

      DevPath = FileDevicePath (Handles[Idx], FilePath);
      if (DevPath != NULL) {
        DEBUG ((DEBUG_INFO, "UiApp: loading %s ...\n", FilePath));
        //
        // Snapshot the whole boot log before the child image can take over
        // (or hang) the machine: SdLogDxe's ReadyToBoot handler persists the
        // full ring so the launch point is always diagnosable afterwards.
        //
        EfiSignalEventReadyToBoot ();
        AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "found, LoadImage...");
        Status = gBS->LoadImage (TRUE, ParentImage, DevPath, NULL, 0, &ChildImage);
        FreePool (DevPath);
        DEBUG ((DEBUG_INFO, "UiApp: LoadImage -> %r\n", Status));
        if (EFI_ERROR (Status)) {
          AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "LoadImage=%r", Status);
        } else {
          AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "loaded, StartImage...");
          Status = gBS->StartImage (ChildImage, NULL, NULL);
          DEBUG ((DEBUG_INFO, "UiApp: StartImage returned %r\n", Status));
          if (EFI_ERROR (Status)) {
            AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "StartImage=%r", Status);
          } else {
            AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "returned OK");
          }
        }
      } else {
        AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "DevPath alloc failed");
        Status = EFI_OUT_OF_RESOURCES;
      }

      break;
    }

    Root->Close (Root);
  }

  if (Status == EFI_NOT_FOUND) {
    AsciiSPrint (mLaunchStage, sizeof (mLaunchStage), "not on %d SFS vols", (UINT32) Count);
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  return Status;
}

// ============================================================================
// Entry Point
// ============================================================================
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  CANVAS                        Canvas;
  TELEMETRY                     Tel;
  BOOT_MENU_ITEM                Selected;
  EFI_INPUT_KEY                 Key;
  UINTN                         Tick;
  BOOLEAN                       Running;
  CHAR8                         Banner[80];

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR (Status) || (Gop == NULL)) {
    Print (L"ChagallUiApp: GOP not found (%r)\n", Status);
    return Status;
  }

  // Prefer Mode 0 (800x1280 2x-scaled on SM-T700)
  if ((Gop->Mode->Mode != 0U) && (Gop->Mode->MaxMode > 0U)) {
    Gop->SetMode (Gop, 0U);
  }

  Canvas.Width  = Gop->Mode->Info->HorizontalResolution;
  Canvas.Height = Gop->Mode->Info->VerticalResolution;
  Canvas.Fb     = AllocateZeroPool ((UINTN)Canvas.Width * Canvas.Height * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Canvas.Fb == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  HsI2c3Init ();
  TmuEnableAll ();
  gBS->Stall (20000); // 20 ms for first TMU sample
  ZeroMem (&Tel, sizeof (Tel));
  MeasureEmmcReadSpeed (&Tel);
  Selected  = BOOT_WIN10;
  Running   = TRUE;
  Tick      = 0;
  Banner[0] = '\0';

  //
  // 019-diag (GPT-6.2) : autodiagnostic SD au demarrage — lecture seule,
  // borne, sans image tierce. Emis dans le ring DEBUG : visible en direct
  // dans la console de log du dashboard et persiste par SdLogDxe.
  //
  {
    UINT32                 Gpx2Con;
    UINT32                 Gpx2Dat;
    UINT32                 Gpx2Pud;
    UINT32                 Cdetect;
    UINTN                  SfsCount;
    UINTN                  BlkIoCount;
    EFI_HANDLE             *Handles;
    EFI_BLOCK_IO_PROTOCOL  *BlkIo;
    VOID                   *Buf;
    UINTN                  Idx;

    Gpx2Con = MmioRead32 (0x13400000u + 0x0C40u);
    Gpx2Dat = MmioRead32 (0x13400000u + 0x0C44u);
    Gpx2Pud = MmioRead32 (0x13400000u + 0x0C48u);
    Cdetect = MmioRead32 (0x12220000u + 0x050u);

    SfsCount = 0;
    Handles  = NULL;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &SfsCount, &Handles)) && (Handles != NULL)) {
      FreePool (Handles);
    }
    BlkIoCount = 0;
    Handles    = NULL;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &BlkIoCount, &Handles)) && (Handles != NULL)) {
      FreePool (Handles);
    }

    DEBUG ((
      DEBUG_INFO,
      "UiApp AUTODIAG: GPX2CON=0x%08x GPX2DAT=0x%08x (CD bit4=%d => carte %a) PUD=0x%08x\n",
      Gpx2Con, Gpx2Dat, (UINT32)((Gpx2Dat >> 4) & 1u),
      ((Gpx2Dat & 0x10u) == 0u) ? "PRESENTE" : "ABSENTE", Gpx2Pud
      ));
    DEBUG ((
      DEBUG_INFO,
      "UiApp AUTODIAG: dw_mmc.2 CDETECT=0x%08x (bit0=%d => %a) | SFS=%d BlkIo=%d\n",
      Cdetect, (UINT32)(Cdetect & 1u),
      ((Cdetect & 1u) == 0u) ? "PRESENTE" : "ABSENTE",
      (UINT32) SfsCount, (UINT32) BlkIoCount
      ));

    Handles = NULL;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &BlkIoCount, &Handles))) {
      for (Idx = 0; Idx < BlkIoCount; Idx++) {
        if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo)) ||
            (BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent)
        {
          continue;
        }
        if (!BlkIo->Media->RemovableMedia && !BlkIo->Media->LogicalPartition) {
          continue;  /* eMMC entier : pas la cible */
        }
        Buf = AllocateAlignedPages (1, (BlkIo->Media->IoAlign > 1u) ? BlkIo->Media->IoAlign : 1u);
        if (Buf == NULL) {
          continue;
        }
        Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, 512, Buf);
        if (EFI_ERROR (Status)) {
          DEBUG ((DEBUG_INFO, "UiApp AUTODIAG: LBA0 %a -> %r\n",
                  BlkIo->Media->RemovableMedia ? "SD" : "part", Status));
        } else {
          DEBUG ((
            DEBUG_INFO,
            "UiApp AUTODIAG: LBA0 %a : sig55AA=%d BPS=0x%02x%02x part0type=0x%02x\n",
            BlkIo->Media->RemovableMedia ? "SD" : "part",
            ((((UINT8 *) Buf)[510] == 0x55) && (((UINT8 *) Buf)[511] == 0xAA)) ? 1 : 0,
            (UINT32)((UINT8 *) Buf)[0x0C], (UINT32)((UINT8 *) Buf)[0x0B],
            (UINT32)((UINT8 *) Buf)[0x1C2]
            ));
        }
        FreeAlignedPages (Buf, 1);
        break;  /* une seule signature suffit */
      }
      if (Handles != NULL) {
        FreePool (Handles);
      }
    }
  }

  SampleTelemetry (&Tel);
  RenderDashboard (&Canvas, &Tel, Selected, Banner);
  Gop->Blt (
         Gop,
         Canvas.Fb,
         EfiBltBufferToVideo,
         0,
         0,
         0,
         0,
         Canvas.Width,
         Canvas.Height,
         0
         );

  while (Running) {
    Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    if (!EFI_ERROR (Status)) {
      Banner[0] = '\0';
      if ((Key.ScanCode == SCAN_UP) || (Key.UnicodeChar == L'w') || (Key.UnicodeChar == L'W')) {
        Selected = (Selected == 0) ? (BOOT_ITEM_COUNT - 1) : (Selected - 1);
      } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L's') || (Key.UnicodeChar == L'S')) {
        Selected = (Selected + 1) % BOOT_ITEM_COUNT;
      } else if (Key.ScanCode == SCAN_ESC) {
        Running = FALSE;
      } else if ((Key.UnicodeChar == CHAR_CARRIAGE_RETURN) || (Key.UnicodeChar == L' ')) {
        switch (Selected) {
          case BOOT_WIN10:
            Status = LaunchEfiByPath (ImageHandle, L"\\EFI\\Microsoft\\Boot\\bootarm.efi");
            if (EFI_ERROR (Status)) {
              AsciiSPrint (Banner, sizeof (Banner), "W10: %a", mLaunchStage);
            }
            break;

          case BOOT_RT81:
            //
            // RT 8.1 lives on its own FAT32 partition (SD P2). The launch
            // path is unique to that volume so LaunchEfiByPath picks it even
            // though both volumes carry \\EFI\\Microsoft\\Boot\\; bootmgr
            // then opens \\EFI\\Microsoft\\Boot\\BCD on ITS OWN volume.
            //
            Status = LaunchEfiByPath (ImageHandle, L"\\rt81-bootarm.efi");
            if (EFI_ERROR (Status)) {
              AsciiSPrint (Banner, sizeof (Banner), "RT81: %a", mLaunchStage);
            }
            break;

          case BOOT_PMOS:
            Status = LaunchEfiByPath (ImageHandle, L"\\EFI\\pmos\\systemd-bootarm.efi");
            if (EFI_ERROR (Status)) {
              Status = LaunchEfiByPath (ImageHandle, L"\\EFI\\pmos\\bootarm.efi");
            }
            if (EFI_ERROR (Status)) {
              AsciiSPrint (Banner, sizeof (Banner), "pmOS: %a", mLaunchStage);
            }
            break;

          case BOOT_DIAG:
            Status = LaunchEfiByPath (ImageHandle, L"\\BootArmTest.efi");
            if (EFI_ERROR (Status)) {
              Status = LaunchEfiByPath (ImageHandle, L"\\EFI\\Boot\\BootArmTest.efi");
            }
            if (EFI_ERROR (Status)) {
              AsciiSPrint (Banner, sizeof (Banner), "J3: %a", mLaunchStage);
            }
            break;

          case BOOT_DIAGV4:
          {
            MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FvFileNode;
            EFI_DEVICE_PATH_PROTOCOL          *FvDp;
            EFI_HANDLE                        DiagImage;

            FvFileNode.Header.Type    = MEDIA_DEVICE_PATH;
            FvFileNode.Header.SubType = MEDIA_PIWG_FW_FILE_DP;
            SetDevicePathNodeLength (&FvFileNode.Header, sizeof (MEDIA_FW_VOL_FILEPATH_DEVICE_PATH));
            CopyGuid (&FvFileNode.FvFileName, &gDiagBootFvFileGuid);
            FvDp = AppendDevicePathNode (NULL, &FvFileNode.Header);
            if (FvDp == NULL) {
              AsciiSPrint (Banner, sizeof (Banner), "DiagBoot: devpath alloc failed");
              break;
            }
            DEBUG ((DEBUG_INFO, "UiApp: launching FV DiagBoot v4...\n"));
            Status = gBS->LoadImage (FALSE, ImageHandle, FvDp, NULL, 0, &DiagImage);
            FreePool (FvDp);
            if (EFI_ERROR (Status)) {
              DEBUG ((DEBUG_INFO, "UiApp: DiagBoot LoadImage -> %r\n", Status));
              AsciiSPrint (Banner, sizeof (Banner), "DiagBoot: LoadImage=%r", Status);
              break;
            }
            Status = gBS->StartImage (DiagImage, NULL, NULL);
            DEBUG ((DEBUG_INFO, "UiApp: DiagBoot StartImage returned %r\n", Status));
            AsciiSPrint (Banner, sizeof (Banner), "DiagBoot: StartImage=%r", Status);
          }
            break;

          case BOOT_TWRP:
            gRT->ResetSystem (
                   EfiResetPlatformSpecific,
                   EFI_SUCCESS,
                   sizeof (L"recovery"),
                   L"recovery"
                   );
            break;

          case BOOT_SHELL:
            Running = FALSE;
            break;

          case BOOT_REBOOT:
            gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
            break;

          case BOOT_SHUTDOWN:
            gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
            break;

          default:
            break;
        }
      }

      if (Running) {
        SampleTelemetry (&Tel);
        RenderDashboard (&Canvas, &Tel, Selected, Banner);
        Gop->Blt (Gop, Canvas.Fb, EfiBltBufferToVideo, 0, 0, 0, 0, Canvas.Width, Canvas.Height, 0);
      }
    } else {
      gBS->Stall (50000); // 50 ms
      Tick++;
      if ((Tick % 10U) == 0U) {
        // Refresh telemetry & live log console every 500 ms
        SampleTelemetry (&Tel);
        RenderDashboard (&Canvas, &Tel, Selected, Banner);
        Gop->Blt (Gop, Canvas.Fb, EfiBltBufferToVideo, 0, 0, 0, 0, Canvas.Width, Canvas.Height, 0);
      }
    }
  }

  FreePool (Canvas.Fb);
  return EFI_SUCCESS;
}
