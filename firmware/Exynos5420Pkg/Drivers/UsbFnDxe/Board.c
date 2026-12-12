/** @file
  SM-T805Y (chagalllte) board glue for the USB device port: clocks and the
  USB3.0 DRD0 PHY (0x12100000) that feeds the DWC3 core at 0x12000000.

  S-Boot does not leave USB in a known state during a normal boot, so clocks
  and PHY are initialized from scratch following the verified SM-T805Y
  Exynos 5420 kernel sequences:
    - clock-exynos5420.c : CLK_SRC_FSYS[22:20], CLK_DIV_FSYS0[27:24]/[19:16],
                           CLK_SRC_MASK_FSYS[20], CLK_GATE_IP_FSYS bits 19+25
    - setup-usb-phy.c    : exynos5_usb_phy30_init(), exynos5_usb_phy30_tune()
                           (peripheral branch, SQRXTUNE=0x3, TXVREFTUNE=0xB),
                           exynos5_usb_phy_crport_ctrl()

  Reference clock: 24 MHz XusbXTI.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "UsbFnDxe.h"

#include <Library/TimerLib.h>

//
// CMU (EXYNOS5_PA_CMU = 0x10010000, regs-clock.h offsets).
//
#define CMU_BASE                 0x10010000
#define CLK_SRC_FSYS             (CMU_BASE + 0x10244)
#define CLK_SRC_MASK_FSYS        (CMU_BASE + 0x10340)
#define CLK_DIV_FSYS0            (CMU_BASE + 0x10548)
#define CLK_GATE_IP_FSYS         (CMU_BASE + 0x10944)

#define SRC_FSYS_USBDRD30_MASK   (0x7u << 20)     // 0 = XXTI (24 MHz)
#define SRC_MASK_FSYS_USBDRD30   (1u << 20)
#define DIV_FSYS0_USBDRD30_MASK  (0xFu << 24)
#define DIV_FSYS0_USBPHY30_MASK  (0xFu << 16)
#define GATE_IP_FSYS_USBDRD30_0  ((1u << 19) | (1u << 25))
#define GATE_IP_FSYS_USBH20      (1u << 18)

//
// MAX77803 MUIC (SM-T700 charger/MUIC combo, kernel i2c-gpio bus 17).
// SDA = GPB3(6), SCL = GPB3(7) @ pinctrl_3 block 0x14010000 (+0xC0 CON,
// +0xC4 DAT). MUIC I2C 7-bit address 0x25 (8-bit 0x4A). CTRL1 (0x0C):
// COMN1SW[2:0] | COMP2SW[5:3]; AP_USB = 0x09 (kernel CTRL1_AP_USB,
// drivers/misc/max77803-muic.c). S-Boot leaves the MUIC in a charge-only
// switch state on recovery boots, so the micro-USB D+/D- never reach the
// DWC3 and the host never enumerates. Route to AP_USB before USB init.
//
#define EXYNOS5420_GPB3_CON      0x140100C0U
#define EXYNOS5420_GPB3_DAT      0x140100C4U
#define MUIC_SDA_BIT             6U
#define MUIC_SCL_BIT             7U
#define MUIC_I2C_ADDR            0x25U
#define MUIC_REG_ID              0x00U
#define MUIC_REG_STATUS1         0x04U
#define MUIC_REG_CTRL1           0x0CU
#define MUIC_CTRL1_SW_MASK       0x3FU
#define MUIC_CTRL1_AP_USB        0x09U

STATIC
VOID
MuicDelay (
  VOID
  )
{
  MicroSecondDelay (5);   // ~100 kHz
}

STATIC
VOID
MuicSclHigh (
  VOID
  )
{
  // Release SCL (input, external pull-up) - open-drain emulation
  MmioAnd32 (EXYNOS5420_GPB3_CON, ~(0xFU << (MUIC_SCL_BIT * 4)));
}

STATIC
VOID
MuicSclLow (
  VOID
  )
{
  MmioOr32 (EXYNOS5420_GPB3_CON, (0x1U << (MUIC_SCL_BIT * 4)));    // output
  MmioAnd32 (EXYNOS5420_GPB3_DAT, ~(1U << MUIC_SCL_BIT));          // drive 0
}

STATIC
VOID
MuicSdaRelease (
  VOID
  )
{
  MmioAnd32 (EXYNOS5420_GPB3_CON, ~(0xFU << (MUIC_SDA_BIT * 4)));  // input
}

STATIC
VOID
MuicSdaLow (
  VOID
  )
{
  MmioOr32 (EXYNOS5420_GPB3_CON, (0x1U << (MUIC_SDA_BIT * 4)));    // output
  MmioAnd32 (EXYNOS5420_GPB3_DAT, ~(1U << MUIC_SDA_BIT));          // drive 0
}

STATIC
UINT32
MuicSdaRead (
  VOID
  )
{
  MuicSdaRelease ();
  return (MmioRead32 (EXYNOS5420_GPB3_DAT) >> MUIC_SDA_BIT) & 1U;
}

STATIC
VOID
MuicStart (
  VOID
  )
{
  MuicSdaRelease ();
  MuicSclHigh ();
  MuicDelay ();
  MuicSdaLow ();       // START: SDA falls while SCL high
  MuicDelay ();
  MuicSclLow ();
}

STATIC
VOID
MuicStop (
  VOID
  )
{
  MuicSdaLow ();
  MuicDelay ();
  MuicSclHigh ();      // STOP: SDA rises while SCL high
  MuicDelay ();
  MuicSdaRelease ();
  MuicDelay ();
}

STATIC
BOOLEAN
MuicWriteByte (
  IN UINT8  Value
  )
{
  UINT32  Idx;
  UINT32  Ack;

  for (Idx = 0; Idx < 8; Idx++) {
    if ((Value & (0x80U >> Idx)) != 0) {
      MuicSdaRelease ();
    } else {
      MuicSdaLow ();
    }

    MuicDelay ();
    MuicSclHigh ();
    MuicDelay ();
    MuicSclLow ();
  }

  MuicSdaRelease ();
  MuicDelay ();
  MuicSclHigh ();
  Ack = MuicSdaRead ();
  MuicDelay ();
  MuicSclLow ();
  return Ack == 0;   // ACK = SDA low during 9th clock
}

STATIC
UINT8
MuicReadByte (
  IN BOOLEAN  Ack
  )
{
  UINT8   Value = 0;
  UINT32  Idx;

  MuicSdaRelease ();

  for (Idx = 0; Idx < 8; Idx++) {
    MuicDelay ();
    MuicSclHigh ();
    Value = (UINT8)((Value << 1) | MuicSdaRead ());
    MuicDelay ();
    MuicSclLow ();
  }

  // ACK/NACK slot
  if (Ack) {
    MuicSdaLow ();   // ACK
  } else {
    MuicSdaRelease ();  // NACK
  }

  MuicDelay ();
  MuicSclHigh ();
  MuicDelay ();
  MuicSclLow ();
  MuicSdaRelease ();
  return Value;
}

STATIC
EFI_STATUS
MuicReadReg (
  IN  UINT8  Reg,
  OUT UINT8   *Value
  )
{
  MuicStart ();
  if (!MuicWriteByte ((UINT8)(MUIC_I2C_ADDR << 1)) ||
      !MuicWriteByte (Reg))
  {
    MuicStop ();
    return EFI_DEVICE_ERROR;
  }

  MuicStart ();                                    // repeated START
  if (!MuicWriteByte ((UINT8)((MUIC_I2C_ADDR << 1) | 1U))) {
    MuicStop ();
    return EFI_DEVICE_ERROR;
  }

  *Value = MuicReadByte (FALSE);                  // NACK (single byte)
  MuicStop ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MuicWriteReg (
  IN UINT8  Reg,
  IN UINT8  Value
  )
{
  MuicStart ();
  if (!MuicWriteByte ((UINT8)(MUIC_I2C_ADDR << 1)) ||
      !MuicWriteByte (Reg) ||
      !MuicWriteByte (Value))
  {
    MuicStop ();
    return EFI_DEVICE_ERROR;
  }

  MuicStop ();
  return EFI_SUCCESS;
}

/**
  Log the MUIC state and route the micro-USB connector to AP_USB if the
  switch is elsewhere (charge-only / UART path left by S-Boot).
**/
VOID
MuicRouteToApUsb (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       Id = 0;
  UINT8       Ctrl1 = 0;
  UINT8       Status1 = 0;

  Status  = MuicReadReg (MUIC_REG_ID, &Id);
  Status |= MuicReadReg (MUIC_REG_CTRL1, &Ctrl1);
  Status |= MuicReadReg (MUIC_REG_STATUS1, &Status1);

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "UsbFn: MUIC read failed (%r)\n", Status));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "UsbFn: MUIC ID=0x%02x CTRL1=0x%02x STATUS1(ADC)=0x%02x\n",
    Id,
    Ctrl1,
    Status1
    ));

  if ((Ctrl1 & MUIC_CTRL1_SW_MASK) != MUIC_CTRL1_AP_USB) {
    DEBUG ((DEBUG_INFO, "UsbFn: MUIC switch not AP_USB, routing now\n"));
    MuicWriteReg (MUIC_REG_CTRL1, (UINT8)((Ctrl1 & ~MUIC_CTRL1_SW_MASK) | MUIC_CTRL1_AP_USB));

    if (!EFI_ERROR (MuicReadReg (MUIC_REG_CTRL1, &Ctrl1))) {
      DEBUG ((DEBUG_INFO, "UsbFn: MUIC CTRL1 now 0x%02x\n", Ctrl1));
    }
  }
}

//
// PMU: DRD0 + USB20 Host PHY isolation (regs-pmu.h).
//
#define PMU_USBDEV_PHY_CONTROL   0x10040704
#define PMU_USBHOST_PHY_CONTROL  0x1004070C
#define PMU_PHY_ENABLE           (1u << 0)

//
// USB 2.0 Host / HSIC PHY (0x12130000) + EHCI (0x12110000) registers
// (Linux drivers/phy/samsung/phy-exynos5250-usb2.c, Exynos 5420).
//
#define USB2_PHY_BASE            0x12130000
#define USB2_EHCI_BASE           0x12110000
#define U2P(x)                   (USB2_PHY_BASE + (x))
#define U2P_HOSTPHYCTRL0         0x00
#define U2P_HSICPHYCTRL1         0x10
#define U2P_HSICPHYCTRL2         0x20
#define U2P_HOSTEHCICTRL         0x30
#define U2P_HOSTOHCICTRL         0x34
#define U2P_USBOTGSYS            0x38

//
// DRD PHY registers (regs-usb3-drd-phy.h).
//
#define PHY(x)                   (DWC3_PHY_BASE + (x))
#define PHY_LINKSYSTEM           0x04
#define PHY_UTMI                 0x08
#define PHY_CLKRST               0x10
#define PHY_REG0                 0x14
#define PHY_REG1                 0x18
#define PHY_PARAM0               0x1C
#define PHY_PARAM1               0x20
#define PHY_TEST                 0x28
#define PHY_BATCHG               0x30
#define PHY_RESUME               0x34

#define LINKSYSTEM_XHCI_VERSION_CONTROL (1u << 27)
#define LINKSYSTEM_FLADJ(x)             ((x) << 1)

#define UTMI_OTGDISABLE          (1u << 6)
#define UTMI_FORCESUSPEND        (1u << 1)
#define UTMI_FORCESLEEP          (1u << 0)

#define CLKRST_SSC_REF_CLK_SEL(x) ((x) << 23)
#define CLKRST_SSC_EN             (1u << 20)
#define CLKRST_REF_SSP_EN         (1u << 19)
#define CLKRST_MPLL_MULTIPLIER(x) ((x) << 11)
#define CLKRST_FSEL(x)            ((x) << 5)
#define CLKRST_RETENABLEN         (1u << 4)
#define CLKRST_REFCLKSEL(x)       ((x) << 2)
#define CLKRST_PORTRESET          (1u << 1)
#define CLKRST_COMMONONN          (1u << 0)

#define CLKSEL_24M               0x5             // EXYNOS5_CLKSEL_24M

#define REG0_CR_WRITE            (1u << 19)
#define REG0_CR_DATA_IN(x)       ((x) << 2)
#define REG0_CR_CAP_DATA         (1u << 1)
#define REG0_CR_CAP_ADDR         (1u << 0)
#define REG1_CR_ACK              (1u << 0)

#define TEST_POWERDOWN_SSP       (1u << 3)
#define TEST_POWERDOWN_HSP       (1u << 2)

#define PARAM0_SQRXTUNE_MASK     (0x7u << 6)
#define PARAM0_SQRXTUNE(x)       ((x) << 6)
#define PARAM0_TXVREFTUNE_MASK   (0xFu << 22)
#define PARAM0_TXVREFTUNE(x)     ((x) << 22)

/**
  Gate the DRD0 link/PHY clocks on and run the suspend/PHY reference clocks
  straight from the 24 MHz crystal (Dwc3.c programs GCTL.PwrDnScale for it).
**/
EFI_STATUS
UsbBoardClockInit (
  VOID
  )
{
  // Route the micro-USB connector to the AP (DWC3) before any USB init:
  // S-Boot leaves the MAX77803 MUIC in a charge-only path on recovery
  // boots and the host would never see our device otherwise.
  MuicRouteToApUsb ();

  MmioAnd32 (CLK_SRC_FSYS, ~SRC_FSYS_USBDRD30_MASK);
  MmioAnd32 (CLK_DIV_FSYS0, ~(DIV_FSYS0_USBDRD30_MASK | DIV_FSYS0_USBPHY30_MASK));
  MmioOr32 (CLK_SRC_MASK_FSYS, SRC_MASK_FSYS_USBDRD30);
  MmioOr32 (CLK_GATE_IP_FSYS, GATE_IP_FSYS_USBDRD30_0);
  return EFI_SUCCESS;
}

/**
  exynos5_usb_phy30_init() for DRD0, 24 MHz reference.
  Called with the DWC3 core and both PHY interfaces held in soft reset.
**/
VOID
UsbBoardPhyInit (
  VOID
  )
{
  UINT32  Reg;

  MmioWrite32 (PMU_USBDEV_PHY_CONTROL, PMU_PHY_ENABLE);

  MmioWrite32 (PHY (PHY_REG0), 0x00000000);
  MmioWrite32 (PHY (PHY_PARAM0), 0x24d4e6e4);
  MmioWrite32 (PHY (PHY_RESUME), 0x00000000);

  MmioWrite32 (
    PHY (PHY_LINKSYSTEM),
    LINKSYSTEM_XHCI_VERSION_CONTROL | LINKSYSTEM_FLADJ (0x20)
    );
  MmioWrite32 (PHY (PHY_PARAM1), 0x03fff020);
  MmioWrite32 (PHY (PHY_BATCHG), 0x00000004);

  Reg  = MmioRead32 (PHY (PHY_TEST));
  Reg &= ~(TEST_POWERDOWN_SSP | TEST_POWERDOWN_HSP);
  MmioWrite32 (PHY (PHY_TEST), Reg);

  MmioWrite32 (PHY (PHY_UTMI), UTMI_OTGDISABLE);

  Reg = CLKRST_REFCLKSEL (3) | CLKRST_FSEL (CLKSEL_24M) |
        CLKRST_MPLL_MULTIPLIER (0x68) | CLKRST_SSC_REF_CLK_SEL (0x88) |
        CLKRST_PORTRESET | CLKRST_RETENABLEN | CLKRST_REF_SSP_EN |
        CLKRST_SSC_EN | CLKRST_COMMONONN;
  MmioWrite32 (PHY (PHY_CLKRST), Reg);
  gBS->Stall (10);
  Reg &= ~CLKRST_PORTRESET;
  MmioWrite32 (PHY (PHY_CLKRST), Reg);

  //
  // Also bring up USB 2.0 Host EHCI (0x12110000) + HSIC0/HSIC1 PHY (0x12130000)
  // so Windows inbox usbehci.sys (ACPI\PNP0D20) can enumerate the XMM7160 modem.
  //
  MmioOr32 (CLK_GATE_IP_FSYS, GATE_IP_FSYS_USBH20);
  MmioWrite32 (PMU_USBHOST_PHY_CONTROL, PMU_PHY_ENABLE);

  Reg = MmioRead32 (U2P (U2P_HOSTPHYCTRL0));
  Reg &= ~(0x7u << 16);
  Reg |= (CLKSEL_24M << 16);
  Reg &= ~((1u << 31) | (1u << 6) | (1u << 5) | (1u << 4) | (1u << 0));
  Reg |= ((1u << 9) | (1u << 2) | (1u << 1));
  MmioWrite32 (U2P (U2P_HOSTPHYCTRL0), Reg);
  gBS->Stall (10);
  Reg &= ~((1u << 2) | (1u << 1));
  MmioWrite32 (U2P (U2P_HOSTPHYCTRL0), Reg);

  Reg = MmioRead32 (U2P (U2P_USBOTGSYS));
  Reg &= ~((0x3u << 9) | (0x7u << 4) | (1u << 3) | (1u << 1) | (1u << 0));
  Reg |= ((0x2u << 9) | (CLKSEL_24M << 4) | (1u << 14) | (1u << 13) | (1u << 12) | (1u << 2));
  MmioWrite32 (U2P (U2P_USBOTGSYS), Reg);
  gBS->Stall (10);
  Reg &= ~((1u << 14) | (1u << 13) | (1u << 12));
  MmioWrite32 (U2P (U2P_USBOTGSYS), Reg);

  Reg = (0x24u << 16) | (0x2u << 23) | (1u << 0);   // REFCLKDIV_12 | REFCLKSEL_DEFAULT | PHYSWRST
  MmioWrite32 (U2P (U2P_HSICPHYCTRL1), Reg);
  MmioWrite32 (U2P (U2P_HSICPHYCTRL2), Reg);
  gBS->Stall (10);
  Reg &= ~(1u << 0);
  MmioWrite32 (U2P (U2P_HSICPHYCTRL1), Reg);
  MmioWrite32 (U2P (U2P_HSICPHYCTRL2), Reg);
  gBS->Stall (80);

  MmioOr32 (U2P (U2P_HOSTEHCICTRL), (1u << 29) | (1u << 28) | (1u << 27) | (1u << 26));
  MmioOr32 (U2P (U2P_HOSTOHCICTRL), (1u << 3));

  DEBUG ((DEBUG_INFO, "UsbFn: EHCI 0x12110000 CAP=0x%08x HCS=0x%08x\n",
          MmioRead32 (USB2_EHCI_BASE + 0x00), MmioRead32 (USB2_EHCI_BASE + 0x04)));
}

/**
  exynos5_usb_phy30_tune(), peripheral branch for CONFIG_CHAGALL:
  squelch 0% (0x3), TX vref +10% (0xB).
**/
VOID
UsbBoardPhyTune (
  VOID
  )
{
  UINT32  Reg;

  Reg  = MmioRead32 (PHY (PHY_PARAM0));
  Reg &= ~(PARAM0_SQRXTUNE_MASK | PARAM0_TXVREFTUNE_MASK);
  Reg |= PARAM0_SQRXTUNE (0x3) | PARAM0_TXVREFTUNE (0xB);
  MmioWrite32 (PHY (PHY_PARAM0), Reg);
}

STATIC
VOID
PhyCrHandshake (
  IN UINT32  Reg,
  IN UINT32  Cmd
  )
{
  UINTN  Timeout;

  MmioWrite32 (PHY (PHY_REG0), Reg | Cmd);
  for (Timeout = 100; Timeout > 0; Timeout--) {
    if (MmioRead32 (PHY (PHY_REG1)) & REG1_CR_ACK) {
      break;
    }
    gBS->Stall (1);
  }
  if (Timeout == 0) {
    DEBUG ((DEBUG_ERROR, "UsbFn: PHY CR handshake timeout 1 (0x%08x)\n", Reg));
  }

  MmioWrite32 (PHY (PHY_REG0), Reg);
  for (Timeout = 100; Timeout > 0; Timeout--) {
    if (!(MmioRead32 (PHY (PHY_REG1)) & REG1_CR_ACK)) {
      break;
    }
    gBS->Stall (1);
  }
  if (Timeout == 0) {
    DEBUG ((DEBUG_ERROR, "UsbFn: PHY CR handshake timeout 2 (0x%08x)\n", Reg));
  }
}

/**
  exynos5_usb_phy_crport_ctrl(): write one PHY control register.
**/
VOID
UsbBoardPhyCrWrite (
  IN UINT16  Address,
  IN UINT16  Data
  )
{
  UINT32  Reg;

  Reg = REG0_CR_DATA_IN (Address);
  MmioWrite32 (PHY (PHY_REG0), Reg);
  PhyCrHandshake (Reg, REG0_CR_CAP_ADDR);

  Reg = REG0_CR_DATA_IN (Data);
  MmioWrite32 (PHY (PHY_REG0), Reg);
  PhyCrHandshake (Reg, REG0_CR_CAP_DATA);
  PhyCrHandshake (Reg, REG0_CR_WRITE);
}

/**
  exynos5_usb_phy30_exit(): power the PHY down for the next OS.
**/
VOID
UsbBoardPhyExit (
  VOID
  )
{
  MmioWrite32 (PHY (PHY_UTMI), UTMI_OTGDISABLE | UTMI_FORCESUSPEND | UTMI_FORCESLEEP);
  MmioAnd32 (PHY (PHY_CLKRST), ~(CLKRST_REF_SSP_EN | CLKRST_SSC_EN | CLKRST_COMMONONN));
  MmioOr32 (PHY (PHY_TEST), TEST_POWERDOWN_SSP | TEST_POWERDOWN_HSP);
  MmioWrite32 (PMU_USBDEV_PHY_CONTROL, 0);
}
