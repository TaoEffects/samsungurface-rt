/** @file
  EDK2 helper for Exynos 5420 MIPI-DSIM1 (0x14500000) & Samsung S6E3HA1 AMOLED
  panel brightness probe (Phase A) / fixed dimming (Phase B).

  PREREQUISITE IN chagalllteMem.c (otherwise Data Abort on 0x14500000!):
    Add to VirtualMemoryTable (MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS = 24, 19 used):
      // DSIM1 MIPI-DSI Host Controller (0x14500000 - 0x1450FFFF)
      VirtualMemoryTable[Index].PhysicalBase = 0x14500000;
      VirtualMemoryTable[Index].VirtualBase  = 0x14500000;
      VirtualMemoryTable[Index].Length       = 0x00010000;
      VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
      Index++;

  SOURCES:
    - Exynos 5420 DSIM1 base 0x14500000: Linux arch/arm/boot/dts/exynos5420.dtsi
    - Register offsets (exynos_reg_ofs) & bits: Linux drivers/gpu/drm/bridge/samsung-dsim.c
    - FIMD1 TRIGCON (0x144201A4): firmware/Exynos5420Pkg/Drivers/SimpleFbDxe/SimpleFbDxe.c
    - S6E3HAx Test Key (0xF0), Update (0xF7): Linux panel-samsung-s6e3ha2.c

  SAFETY:
    - Phase A (PANEL_APPLY_DIMMING_40PCT == 0) is READ-ONLY on panel state:
      reads RDDID (0x04), RDDPM (0x0A), and dumps current S-Boot 0xB2/0xB6/0x55 bytes.
    - Phase B (PANEL_APPLY_DIMMING_40PCT == 1) MUST remain 0 until exact S6E3HA1
      0xB2 bytes from Samsung klimtwifi s6e3ha1_param.h + Phase A dump are verified
      and signed in docs/equipe/REVUES.md.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define PANEL_APPLY_DIMMING_40PCT   1  // v6K : AOR 08 00 valide en direct par tao le 13/12 (dsim_live.py)

//
// FIMD1 Command-Mode HW trigger (must be paused before sending SFR DSI cmds)
//
#define EXYNOS5420_FIMD1_BASE       0x14400000U
#define FIMD1_TRIGCON_OFFSET        0x201A4U
#define FIMD1_TRIGCON_HWTRGEN       BIT3

//
// Exynos 5420 MIPI DSIM1 (exynos_reg_ofs layout from samsung-dsim.c)
//
#define EXYNOS5420_DSIM1_BASE       0x14500000U
#define DSIM_STATUS_REG             0x00U
#define DSIM_CONFIG_REG             0x10U
#define DSIM_ESCMODE_REG            0x14U
#define DSIM_INTSRC_REG             0x2CU
#define DSIM_PKTHDR_REG             0x34U
#define DSIM_PAYLOAD_REG            0x38U
#define DSIM_RXFIFO_REG             0x3CU
#define DSIM_FIFOCTRL_REG           0x44U

// DSIM_STATUS_REG bits
#define DSIM_PLL_STABLE             BIT31
#define DSIM_TX_READY_HS_CLK        BIT10
#define DSIM_STOP_STATE_DAT_MASK    0x0FU

// DSIM_INTSRC_REG bits (Write-1-to-Clear)
#define DSIM_INT_SFR_FIFO_EMPTY     BIT29
#define DSIM_INT_SFR_HDR_EMPTY      BIT28
#define DSIM_INT_FRAME_DONE         BIT24
#define DSIM_INT_RX_DONE            BIT18

// DSIM_FIFOCTRL_REG bits
#define DSIM_RX_DATA_FULL           BIT25
#define DSIM_RX_DATA_EMPTY          BIT24
#define DSIM_SFR_HEADER_FULL        BIT23
#define DSIM_SFR_HEADER_EMPTY       BIT22
#define DSIM_SFR_PAYLOAD_FULL       BIT21
#define DSIM_SFR_PAYLOAD_EMPTY      BIT20
#define DSIM_I80_HEADER_EMPTY       BIT18
#define DSIM_I80_PAYLOAD_EMPTY      BIT16

// MIPI DSI Data Types (DI)
#define MIPI_DSI_DCS_SHORT_WRITE        0x05U
#define MIPI_DSI_DCS_SHORT_WRITE_PARAM  0x15U
#define MIPI_DSI_DCS_READ               0x06U
#define MIPI_DSI_SET_MAX_RETURN_PKT     0x37U
#define MIPI_DSI_DCS_LONG_WRITE         0x39U

#define MIPI_DSI_RX_DCS_SHORT_1B        0x21U
#define MIPI_DSI_RX_DCS_SHORT_2B        0x22U
#define MIPI_DSI_RX_DCS_LONG            0x1CU

#define DSIM_POLL_TIMEOUT_US        50000U

STATIC
UINT32
DsimRead (
  IN UINT32  Offset
  )
{
  return MmioRead32 (EXYNOS5420_DSIM1_BASE + Offset);
}

STATIC
VOID
DsimWrite (
  IN UINT32  Offset,
  IN UINT32  Value
  )
{
  MmioWrite32 (EXYNOS5420_DSIM1_BASE + Offset, Value);
}

STATIC
EFI_STATUS
DsimWaitMaskSet (
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Elapsed;

  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 10U) {
    if ((DsimRead (Offset) & Mask) == Mask) {
      return EFI_SUCCESS;
    }
    MicroSecondDelay (10);
  }
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DsimWaitMaskClear (
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Elapsed;

  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 10U) {
    if ((DsimRead (Offset) & Mask) == 0U) {
      return EFI_SUCCESS;
    }
    MicroSecondDelay (10);
  }
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DsimWaitSfrEmpty (
  VOID
  )
{
  return DsimWaitMaskSet (
           DSIM_FIFOCTRL_REG,
           DSIM_SFR_HEADER_EMPTY | DSIM_SFR_PAYLOAD_EMPTY,
           DSIM_POLL_TIMEOUT_US
           );
}

STATIC
EFI_STATUS
DsimSendShort (
  IN UINT8  DataType,
  IN UINT8  Data0,
  IN UINT8  Data1
  )
{
  EFI_STATUS  Status;
  UINT32      Hdr;

  Status = DsimWaitMaskClear (DSIM_FIFOCTRL_REG, DSIM_SFR_HEADER_FULL, DSIM_POLL_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DsimWrite (DSIM_INTSRC_REG, DSIM_INT_SFR_HDR_EMPTY | DSIM_INT_SFR_FIFO_EMPTY);
  Hdr = ((UINT32)DataType) | ((UINT32)Data0 << 8) | ((UINT32)Data1 << 16);
  DsimWrite (DSIM_PKTHDR_REG, Hdr);
  return DsimWaitSfrEmpty ();
}

STATIC
EFI_STATUS
DsimSendLong (
  IN UINT8        DataType,
  IN CONST UINT8  *Data,
  IN UINT16       Len
  )
{
  EFI_STATUS  Status;
  UINT16      Idx;
  UINT32      Word;
  UINT32      Hdr;

  // samsung-dsim.c rule: push ALL payload words into DSIM_PAYLOAD_REG BEFORE DSIM_PKTHDR_REG.
  for (Idx = 0; Idx < Len; Idx += 4U) {
    Word = (UINT32)Data[Idx];
    if ((Idx + 1U) < Len) { Word |= ((UINT32)Data[Idx + 1U] << 8); }
    if ((Idx + 2U) < Len) { Word |= ((UINT32)Data[Idx + 2U] << 16); }
    if ((Idx + 3U) < Len) { Word |= ((UINT32)Data[Idx + 3U] << 24); }

    Status = DsimWaitMaskClear (DSIM_FIFOCTRL_REG, DSIM_SFR_PAYLOAD_FULL, DSIM_POLL_TIMEOUT_US);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    DsimWrite (DSIM_PAYLOAD_REG, Word);
  }

  Status = DsimWaitMaskClear (DSIM_FIFOCTRL_REG, DSIM_SFR_HEADER_FULL, DSIM_POLL_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DsimWrite (DSIM_INTSRC_REG, DSIM_INT_SFR_HDR_EMPTY | DSIM_INT_SFR_FIFO_EMPTY);
  Hdr = ((UINT32)DataType) | (((UINT32)Len & 0xFFU) << 8) | ((((UINT32)Len >> 8) & 0xFFU) << 16);
  DsimWrite (DSIM_PKTHDR_REG, Hdr);
  return DsimWaitSfrEmpty ();
}

STATIC
EFI_STATUS
DsimDcsWrite (
  IN CONST UINT8  *Seq,
  IN UINT16       Len
  )
{
  if ((Seq == NULL) || (Len == 0U)) {
    return EFI_INVALID_PARAMETER;
  }
  if (Len == 1U) {
    return DsimSendShort (MIPI_DSI_DCS_SHORT_WRITE, Seq[0], 0U);
  }
  if (Len == 2U) {
    return DsimSendShort (MIPI_DSI_DCS_SHORT_WRITE_PARAM, Seq[0], Seq[1]);
  }
  return DsimSendLong (MIPI_DSI_DCS_LONG_WRITE, Seq, Len);
}

STATIC
EFI_STATUS
DsimDcsRead (
  IN  UINT8   Reg,
  OUT UINT8   *OutBuf,
  IN  UINT16  ReadLen,
  OUT UINT16  *ActualLen OPTIONAL
  )
{
  EFI_STATUS  Status;
  UINT32      Hdr;
  UINT8       RxType;
  UINT16      Count;
  UINT16      Idx;
  UINT32      Word;

  if ((OutBuf == NULL) || (ReadLen == 0U)) {
    return EFI_INVALID_PARAMETER;
  }
  if (ActualLen != NULL) {
    *ActualLen = 0U;
  }

  // Drain any stale RX FIFO words
  for (Idx = 0; Idx < 32U; Idx++) {
    if ((DsimRead (DSIM_FIFOCTRL_REG) & DSIM_RX_DATA_EMPTY) != 0U) {
      break;
    }
    (VOID)DsimRead (DSIM_RXFIFO_REG);
  }

  Status = DsimSendShort (MIPI_DSI_SET_MAX_RETURN_PKT, (UINT8)(ReadLen & 0xFFU), (UINT8)(ReadLen >> 8));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DsimWrite (DSIM_INTSRC_REG, DSIM_INT_RX_DONE);
  Status = DsimSendShort (MIPI_DSI_DCS_READ, Reg, 0U);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = DsimWaitMaskSet (DSIM_INTSRC_REG, DSIM_INT_RX_DONE, DSIM_POLL_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((DsimRead (DSIM_FIFOCTRL_REG) & DSIM_RX_DATA_EMPTY) != 0U) {
    return EFI_DEVICE_ERROR;
  }

  Hdr    = DsimRead (DSIM_RXFIFO_REG);
  RxType = (UINT8)(Hdr & 0x3FU);

  if (RxType == MIPI_DSI_RX_DCS_SHORT_1B) {
    OutBuf[0] = (UINT8)((Hdr >> 8) & 0xFFU);
    if (ActualLen != NULL) { *ActualLen = 1U; }
    return EFI_SUCCESS;
  }
  if (RxType == MIPI_DSI_RX_DCS_SHORT_2B) {
    OutBuf[0] = (UINT8)((Hdr >> 8) & 0xFFU);
    if (ReadLen >= 2U) {
      OutBuf[1] = (UINT8)((Hdr >> 16) & 0xFFU);
      if (ActualLen != NULL) { *ActualLen = 2U; }
    } else if (ActualLen != NULL) {
      *ActualLen = 1U;
    }
    return EFI_SUCCESS;
  }
  if (RxType == MIPI_DSI_RX_DCS_LONG) {
    Count = (UINT16)((Hdr >> 8) & 0xFFFFU);
    if (Count > ReadLen) {
      Count = ReadLen;
    }
    for (Idx = 0; Idx < Count; Idx += 4U) {
      if ((DsimRead (DSIM_FIFOCTRL_REG) & DSIM_RX_DATA_EMPTY) != 0U) {
        break;
      }
      Word = DsimRead (DSIM_RXFIFO_REG);
      OutBuf[Idx] = (UINT8)(Word & 0xFFU);
      if ((Idx + 1U) < Count) { OutBuf[Idx + 1U] = (UINT8)((Word >> 8) & 0xFFU); }
      if ((Idx + 2U) < Count) { OutBuf[Idx + 2U] = (UINT8)((Word >> 16) & 0xFFU); }
      if ((Idx + 3U) < Count) { OutBuf[Idx + 3U] = (UINT8)((Word >> 24) & 0xFFU); }
    }
    if (ActualLen != NULL) {
      *ActualLen = Idx < Count ? Idx : Count;
    }
    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_ERROR, "DsimDcsRead(0x%02x): unexpected RX pkt 0x%08x\n", Reg, Hdr));
  return EFI_DEVICE_ERROR;
}

STATIC
VOID
DumpHexBytes (
  IN CONST CHAR8  *Tag,
  IN CONST UINT8  *Buf,
  IN UINT16       Len
  )
{
  UINT16  Idx;

  DEBUG ((DEBUG_INFO, "DSIM %a (%uB):", Tag, Len));
  for (Idx = 0; Idx < Len; Idx++) {
    DEBUG ((DEBUG_INFO, " %02x", Buf[Idx]));
  }
  DEBUG ((DEBUG_INFO, "\n"));
}

/**
  Probe DSIM1 + S6E3HA1 registers (Phase A, read-only) and optionally apply a
  fixed ~40% brightness sequence (Phase B, disabled until REVUES.md sign-off).
**/
EFI_STATUS
EFIAPI
PanelBrightnessProbeAndApply (
  VOID
  )
{
  STATIC CONST UINT8  TestKeyOn[]  = { 0xF0, 0x5A, 0x5A };
  STATIC CONST UINT8  TestKeyOff[] = { 0xF0, 0xA5, 0xA5 };
  UINT32              StatusReg;
  UINT32              ConfigReg;
  UINT32              FifoReg;
  UINT32              SavedTrigCon;
  UINT8               Buf[36];
  UINT16              Actual;
  EFI_STATUS          Status;

  StatusReg = DsimRead (DSIM_STATUS_REG);
  ConfigReg = DsimRead (DSIM_CONFIG_REG);
  FifoReg   = DsimRead (DSIM_FIFOCTRL_REG);

  DEBUG ((
    DEBUG_INFO,
    "DSIM1: STATUS=0x%08x CONFIG=0x%08x ESC=0x%08x FIFO=0x%08x\n",
    StatusReg,
    ConfigReg,
    DsimRead (DSIM_ESCMODE_REG),
    FifoReg
    ));

  if ((StatusReg & DSIM_PLL_STABLE) == 0U) {
    DEBUG ((DEBUG_ERROR, "DSIM1: PLL not stable, aborting probe\n"));
    return EFI_NOT_READY;
  }

  // Pause FIMD1 HW TE triggers while talking over SFR command FIFO
  SavedTrigCon = MmioRead32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET);
  MmioWrite32 (
    EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET,
    SavedTrigCon & ~FIMD1_TRIGCON_HWTRGEN
    );
  MicroSecondDelay (20000);
  (VOID)DsimWaitMaskSet (
          DSIM_FIFOCTRL_REG,
          DSIM_I80_HEADER_EMPTY | DSIM_I80_PAYLOAD_EMPTY,
          DSIM_POLL_TIMEOUT_US
          );

  // Phase A: Read standard DCS ID & Power Mode, then Samsung vendor registers under 0xF0
  Status = DsimDcsRead (0x04, Buf, 3, &Actual);
  if (!EFI_ERROR (Status)) { DumpHexBytes ("RDDID(04)", Buf, Actual); }
  else { DEBUG ((DEBUG_ERROR, "DSIM1: RDDID(04) failed %r\n", Status)); }

  Status = DsimDcsRead (0x0A, Buf, 1, &Actual);
  if (!EFI_ERROR (Status)) { DumpHexBytes ("RDDPM(0A)", Buf, Actual); }

  Status = DsimDcsWrite (TestKeyOn, sizeof (TestKeyOn));
  if (!EFI_ERROR (Status)) {
    if (!EFI_ERROR (DsimDcsRead (0xB2, Buf, 8, &Actual))) { DumpHexBytes ("AID(B2)", Buf, Actual); }
    if (!EFI_ERROR (DsimDcsRead (0xB6, Buf, 8, &Actual))) { DumpHexBytes ("ELVSS(B6)", Buf, Actual); }
    if (!EFI_ERROR (DsimDcsRead (0x55, Buf, 2, &Actual))) { DumpHexBytes ("ACL(55)", Buf, Actual); }

#if PANEL_APPLY_DIMMING_40PCT
    // Phase B1: 60% AOR OFF (~40% brightness on 2560-line S6E3HA1), keeping S-Boot
    // ELVSS (0xB6 = 9C 0F ...) and Gamma (0xCA) untouched.
    // MUST remain disabled (0) until reviewed & signed in docs/equipe/REVUES.md.
    {
      STATIC CONST UINT8  Aid40Pct[]   = { 0xB2, 0x08, 0x00, 0x08, 0x00 };  // v6K : 0x0800 lignes OFF
      STATIC CONST UINT8  UpdateHigh[] = { 0xF7, 0x03 };
      STATIC CONST UINT8  UpdateLow[]  = { 0xF7, 0x00 };

      Status = DsimDcsWrite (Aid40Pct, sizeof (Aid40Pct));
      if (!EFI_ERROR (Status)) {
        Status = DsimDcsWrite (UpdateHigh, sizeof (UpdateHigh));
        MicroSecondDelay (1);
        if (!EFI_ERROR (Status)) {
          Status = DsimDcsWrite (UpdateLow, sizeof (UpdateLow));
        }
      }
      if (!EFI_ERROR (DsimDcsRead (0xB2, Buf, 8, &Actual))) {
        DumpHexBytes ("AID-POST(B2)", Buf, Actual);
      } else {
        DEBUG ((DEBUG_ERROR, "DSIM1: AID-POST(B2) read failed\n"));
      }
    }
#endif

    (VOID)DsimDcsWrite (TestKeyOff, sizeof (TestKeyOff));
  } else {
    DEBUG ((DEBUG_ERROR, "DSIM1: TestKeyOn(F0) failed %r\n", Status));
  }

  // Restore FIMD1 HW TE trigger
  MmioWrite32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET, SavedTrigCon);
  return Status;
}
