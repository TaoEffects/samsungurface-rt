/** @file
  Synopsys DesignWare MMC (dw_mmc1) SDIO low-level transport for Milestone J1.

  Implements polled command execution (CMD0/3/5/7/52) and single-descriptor
  32-bit IDMAC transfer (CMD53 4-byte read) on Exynos 5420 dw_mmc1.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "dwmmc_sdio.h"
#include "bcm4354_j1.h"

#define OSLOG_EXTERN
#include "oslog.h"

//
// DesignWare MMC register offsets (aligned with DwMmcHcDxe.c)
//
#define DWMMC_CTRL          0x000u
#define DWMMC_PWREN         0x004u
#define DWMMC_CLKDIV        0x008u
#define DWMMC_CLKSRC        0x00Cu
#define DWMMC_CLKENA        0x010u
#define DWMMC_TMOUT         0x014u
#define DWMMC_CTYPE         0x018u
#define DWMMC_BLKSIZ        0x01Cu
#define DWMMC_BYTCNT        0x020u
#define DWMMC_INTMASK       0x024u
#define DWMMC_CMDARG        0x028u
#define DWMMC_CMD           0x02Cu
#define DWMMC_RESP0         0x030u
#define DWMMC_RINTSTS       0x044u
#define DWMMC_STATUS        0x048u
#define DWMMC_FIFOTH        0x04Cu
#define DWMMC_UHS_REG       0x074u
#define DWMMC_BMOD          0x080u
#define DWMMC_PLDMND        0x084u
#define DWMMC_DBADDR        0x088u
#define DWMMC_IDSTS         0x08Cu
#define DWMMC_IDINTEN       0x090u
#define DWMMC_CLKSEL        0x09Cu

#define CTRL_RESET          (1u << 0)
#define CTRL_FIFO_RESET     (1u << 1)
#define CTRL_DMA_RESET      (1u << 2)
#define CTRL_ALL_RESET      (CTRL_RESET | CTRL_FIFO_RESET | CTRL_DMA_RESET)
#define CTRL_INT_ENABLE     (1u << 4)
#define CTRL_USE_IDMAC      (1u << 25)

#define CLKENA_ENABLE       (1u << 0)
#define CTYPE_1BIT          0x00000000u
#define CTYPE_4BIT          0x00000001u

#define CMD_RESP_EXP        (1u << 6)
#define CMD_CHECK_CRC       (1u << 8)
#define CMD_DATA_EXP        (1u << 9)
#define CMD_WAIT_PRVDATA    (1u << 13)
#define CMD_INIT            (1u << 15)
#define CMD_UPD_CLK         (1u << 21)
#define CMD_USE_HOLD_REG    (1u << 29)
#define CMD_START           (1u << 31)

#define RINTSTS_RE          (1u << 1)
#define RINTSTS_CMD_DONE    (1u << 2)
#define RINTSTS_DTO         (1u << 3)
#define RINTSTS_RCRC        (1u << 6)
#define RINTSTS_DCRC        (1u << 7)
#define RINTSTS_RTO         (1u << 8)
#define RINTSTS_DRTO        (1u << 9)
#define RINTSTS_HTO         (1u << 10)
#define RINTSTS_FRUN        (1u << 11)
#define RINTSTS_HLE         (1u << 12)
#define RINTSTS_SBE         (1u << 13)
#define RINTSTS_EBE         (1u << 15)
#define RINTSTS_ALL         0xFFFFFFFFu
#define RINTSTS_CMD_ERR     (RINTSTS_RE | RINTSTS_RCRC | RINTSTS_RTO | RINTSTS_HLE)
#define RINTSTS_DATA_ERR    (RINTSTS_DCRC | RINTSTS_DRTO | RINTSTS_FRUN | RINTSTS_SBE | RINTSTS_EBE)

#define STATUS_DATA_BUSY    (1u << 9)

#define BMOD_SWRESET        (1u << 0)
#define BMOD_FB             (1u << 1)
#define BMOD_DE             (1u << 7)

#define IDSTS_RI            (1u << 1)
#define IDSTS_FBE           (1u << 2)
#define IDSTS_DU            (1u << 4)
#define IDSTS_CES           (1u << 5)
#define IDSTS_ERR           (IDSTS_FBE | IDSTS_DU | IDSTS_CES)
#define IDSTS_ALL           0x3FFu

#define DES0_LD             (1u << 2)
#define DES0_FD             (1u << 3)
#define DES0_OWN            (1u << 31)

#define DWMMC_SDR_TIMING    0x03040000u
#define DWMMC_TIMEOUT_US    200000u

static __inline ULONG
DwRead32 (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          Offset
  )
{
  return READ_REGISTER_ULONG ((volatile ULONG *)(Host->Base + Offset));
}

static __inline VOID
DwWrite32 (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          Offset,
  IN ULONG          Value
  )
{
  WRITE_REGISTER_ULONG ((volatile ULONG *)(Host->Base + Offset), Value);
}

static NTSTATUS
DwWaitDataNotBusy (
  IN PDW_SDIO_HOST  Host
  )
{
  ULONG  Elapsed;

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 10) {
    if ((DwRead32 (Host, DWMMC_STATUS) & STATUS_DATA_BUSY) == 0) {
      return STATUS_SUCCESS;
    }
    KeStallExecutionProcessor (10);
  }
  return STATUS_IO_TIMEOUT;
}

static NTSTATUS
DwUpdateClock (
  IN PDW_SDIO_HOST  Host
  )
{
  ULONG  Elapsed;

  DwWrite32 (Host, DWMMC_CMDARG, 0);
  DwWrite32 (Host, DWMMC_CMD, CMD_START | CMD_UPD_CLK | CMD_WAIT_PRVDATA);

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 10) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      return STATUS_SUCCESS;
    }
    KeStallExecutionProcessor (10);
  }
  return STATUS_IO_TIMEOUT;
}

static NTSTATUS
DwResetFifoAndDma (
  IN PDW_SDIO_HOST  Host
  )
{
  ULONG  Elapsed;

  DwWrite32 (Host, DWMMC_CTRL, DwRead32 (Host, DWMMC_CTRL) | CTRL_FIFO_RESET | CTRL_DMA_RESET);
  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 10) {
    if ((DwRead32 (Host, DWMMC_CTRL) & (CTRL_FIFO_RESET | CTRL_DMA_RESET)) == 0) {
      return STATUS_SUCCESS;
    }
    KeStallExecutionProcessor (10);
  }
  return STATUS_IO_TIMEOUT;
}

NTSTATUS
DwSdioInit (
  OUT PDW_SDIO_HOST  Host,
  IN  PUCHAR         Base,
  IN  ULONG          SourceClockHz
  )
{
  PHYSICAL_ADDRESS  Low;
  PHYSICAL_ADDRESS  High;
  PHYSICAL_ADDRESS  Skip;
  PVOID             Pool;
  ULONG             Elapsed;

  RtlZeroMemory (Host, sizeof (*Host));
  Host->Base = Base;
  Host->SourceClockHz = SourceClockHz;

  Low.QuadPart = 0;
  High.QuadPart = 0xFFFFFFFFull;
  Skip.QuadPart = 0;
  Pool = MmAllocateContiguousMemorySpecifyCache (PAGE_SIZE, Low, High, Skip, MmNonCached);
  if (Pool == NULL) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory (Pool, PAGE_SIZE);

  // First 256 bytes hold IDMAC descriptors; offset +0x100 holds the bounce buffer.
  Host->DmaDesc     = (DW_IDMAC_DESC *)Pool;
  Host->DmaDescPhys = (ULONG)MmGetPhysicalAddress (Pool).LowPart;
  Host->DmaBuf      = (PUCHAR)Pool + 0x100;
  Host->DmaBufPhys  = Host->DmaDescPhys + 0x100;

  DwWrite32 (Host, DWMMC_PWREN, 1u);
  DwWrite32 (Host, DWMMC_UHS_REG, 0u);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_ALL_RESET);
  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 10) {
    if ((DwRead32 (Host, DWMMC_CTRL) & CTRL_ALL_RESET) == 0) {
      break;
    }
    KeStallExecutionProcessor (10);
  }
  if ((DwRead32 (Host, DWMMC_CTRL) & CTRL_ALL_RESET) != 0) {
    DwSdioCleanup (Host);
    return STATUS_DEVICE_NOT_READY;
  }

  DwWrite32 (Host, DWMMC_BMOD, BMOD_SWRESET);
  for (Elapsed = 0; Elapsed < 10000; Elapsed += 10) {
    if ((DwRead32 (Host, DWMMC_BMOD) & BMOD_SWRESET) == 0) {
      break;
    }
    KeStallExecutionProcessor (10);
  }

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_INTMASK, 0u);
  DwWrite32 (Host, DWMMC_IDINTEN, 0u);
  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);
  DwWrite32 (Host, DWMMC_TMOUT, 0xFFFFFFFFu);
  DwWrite32 (Host, DWMMC_FIFOTH, 0x203F0040u);
  DwWrite32 (Host, DWMMC_CLKSEL, DWMMC_SDR_TIMING);
  DwWrite32 (Host, DWMMC_CTYPE, CTYPE_1BIT);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE);

  return DwSdioSetClock (Host, 400000u);
}

VOID
DwSdioCleanup (
  IN OUT PDW_SDIO_HOST  Host
  )
{
  if (Host->Base != NULL) {
    DwWrite32 (Host, DWMMC_CLKENA, 0u);
    DwWrite32 (Host, DWMMC_INTMASK, 0u);
    DwWrite32 (Host, DWMMC_CTRL, 0u);
    DwWrite32 (Host, DWMMC_PWREN, 0u);
  }
  if (Host->DmaDesc != NULL) {
    MmFreeContiguousMemorySpecifyCache (Host->DmaDesc, PAGE_SIZE, MmNonCached);
    Host->DmaDesc = NULL;
    Host->DmaBuf  = NULL;
  }
}

NTSTATUS
DwSdioSetClock (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          TargetHz
  )
{
  NTSTATUS  Status;
  ULONG     Div;

  if (TargetHz == 0) {
    return STATUS_INVALID_PARAMETER;
  }

  Status = DwWaitDataNotBusy (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  DwWrite32 (Host, DWMMC_CLKENA, 0u);
  DwWrite32 (Host, DWMMC_CLKSRC, 0u);
  Status = DwUpdateClock (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  if (TargetHz >= Host->SourceClockHz) {
    Div = 0;
  } else {
    Div = (Host->SourceClockHz + (2u * TargetHz) - 1u) / (2u * TargetHz);
    if (Div > 0xFFu) {
      Div = 0xFFu;
    }
  }

  DwWrite32 (Host, DWMMC_CLKDIV, Div);
  Status = DwUpdateClock (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  DwWrite32 (Host, DWMMC_CLKENA, CLKENA_ENABLE);
  return DwUpdateClock (Host);
}

VOID
DwSdioSetBusWidth (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          Bits
  )
{
  DwWrite32 (Host, DWMMC_CTYPE, (Bits == 4u) ? CTYPE_4BIT : CTYPE_1BIT);
}

NTSTATUS
DwSdioSendCmd (
  IN  PDW_SDIO_HOST  Host,
  IN  ULONG          CmdIndex,
  IN  ULONG          Arg,
  IN  BOOLEAN        WaitResp,
  IN  BOOLEAN        CheckCrc,
  IN  BOOLEAN        IsInit,
  OUT PULONG         Resp0 OPTIONAL
  )
{
  ULONG  Flags;
  ULONG  Elapsed;
  ULONG  Rint;

  Flags = (CmdIndex & 0x3Fu) | CMD_START | CMD_USE_HOLD_REG;
  if (IsInit) {
    Flags |= CMD_INIT;
  }
  if (WaitResp) {
    Flags |= CMD_RESP_EXP;
    if (CheckCrc) {
      Flags |= CMD_CHECK_CRC;
    }
  }

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      break;
    }
    KeStallExecutionProcessor (5);
  }

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_CMDARG, Arg);
  DwWrite32 (Host, DWMMC_CMD, Flags);

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      break;
    }
    KeStallExecutionProcessor (5);
  }

  // Wait for CMD_DONE|HLE so a late CMD_DONE after RTO never leaks into the next command.
  Rint = 0;
  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    Rint = DwRead32 (Host, DWMMC_RINTSTS);
    if ((Rint & (RINTSTS_CMD_DONE | RINTSTS_HLE)) != 0) {
      Rint |= DwRead32 (Host, DWMMC_RINTSTS);
      break;
    }
    KeStallExecutionProcessor (5);
  }

  Host->LastRintSts = Rint;
  if ((Elapsed >= DWMMC_TIMEOUT_US) || ((Rint & RINTSTS_CMD_ERR) != 0)) {
    DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
    return ((Elapsed >= DWMMC_TIMEOUT_US) || ((Rint & RINTSTS_RTO) != 0))
           ? STATUS_IO_TIMEOUT
           : STATUS_DEVICE_DATA_ERROR;
  }

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_CMD_DONE);
  if (Resp0 != NULL) {
    *Resp0 = DwRead32 (Host, DWMMC_RESP0);
  }
  return STATUS_SUCCESS;
}

NTSTATUS
DwSdioCmd52 (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     ULONG          Addr,
  IN OUT PUCHAR         Data,
  OUT    PUCHAR         R5Flags OPTIONAL
  )
{
  ULONG     Arg;
  ULONG     Resp;
  UCHAR     Flags;
  NTSTATUS  Status;

  Arg = SDIO_CMD52_ARG (Write, Func, FALSE, Addr, (Write && (Data != NULL)) ? *Data : 0);
  Status = DwSdioSendCmd (Host, SDIO_CMD_RW_DIRECT, Arg, TRUE, TRUE, FALSE, &Resp);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Flags = (UCHAR)((Resp >> 8) & 0xFFu);
  if (R5Flags != NULL) {
    *R5Flags = Flags;
  }
  if ((Resp & SDIO_R5_ERR_FLAGS) != 0) {
    return STATUS_UNSUCCESSFUL;
  }
  if (!Write && (Data != NULL)) {
    *Data = SDIO_R5_DATA (Resp);
  }
  return STATUS_SUCCESS;
}

NTSTATUS
DwSdioCmd53Read4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  OUT PULONG         Value
  )
{
  NTSTATUS  Status;
  ULONG     Arg;
  ULONG     CmdFlags;
  ULONG     Elapsed;
  ULONG     Rint;
  ULONG     IdSts;
  BOOLEAN   DmaDone;

  if ((Host->DmaDesc == NULL) || (Host->DmaBuf == NULL) || (Value == NULL)) {
    return STATUS_INVALID_PARAMETER;
  }

  Status = DwWaitDataNotBusy (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Status = DwResetFifoAndDma (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  DwWrite32 (Host, DWMMC_BMOD, BMOD_SWRESET);
  for (Elapsed = 0; Elapsed < 1000; Elapsed++) {
    if ((DwRead32 (Host, DWMMC_BMOD) & BMOD_SWRESET) == 0) {
      break;
    }
    KeStallExecutionProcessor (1);
  }
  DwWrite32 (Host, DWMMC_BMOD, 0u);

  RtlZeroMemory (Host->DmaBuf, 16);
  Host->DmaDesc[0].Des0 = DES0_OWN | DES0_FD | DES0_LD;
  Host->DmaDesc[0].Des1 = 4u;
  Host->DmaDesc[0].Des2 = Host->DmaBufPhys;
  Host->DmaDesc[0].Des3 = 0u;

  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);
  DwWrite32 (Host, DWMMC_IDINTEN, 0u);
  DwWrite32 (Host, DWMMC_DBADDR, Host->DmaDescPhys);
  DwWrite32 (Host, DWMMC_TMOUT, 0xFFFFFFFFu);
  DwWrite32 (Host, DWMMC_BLKSIZ, 4u);
  DwWrite32 (Host, DWMMC_BYTCNT, 4u);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE | CTRL_USE_IDMAC);
  DwWrite32 (Host, DWMMC_BMOD, BMOD_FB | BMOD_DE);
  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);

  Arg = SDIO_CMD53_ARG (FALSE, Func, FALSE, TRUE, Addr, 4u);
  CmdFlags = SDIO_CMD_RW_EXTENDED | CMD_START | CMD_USE_HOLD_REG |
             CMD_RESP_EXP | CMD_CHECK_CRC | CMD_DATA_EXP | CMD_WAIT_PRVDATA;
  DwWrite32 (Host, DWMMC_CMDARG, Arg);
  DwWrite32 (Host, DWMMC_CMD, CmdFlags);
  DwWrite32 (Host, DWMMC_PLDMND, 1u);

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      break;
    }
    KeStallExecutionProcessor (5);
  }

  Rint = 0;
  IdSts = 0;
  DmaDone = FALSE;
  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 10) {
    Rint  = DwRead32 (Host, DWMMC_RINTSTS);
    IdSts = DwRead32 (Host, DWMMC_IDSTS);
    if (((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) || ((IdSts & IDSTS_ERR) != 0)) {
      break;
    }
    if ((Rint & RINTSTS_DTO) != 0) {
      DmaDone = (((IdSts & IDSTS_RI) != 0) || ((Host->DmaDesc[0].Des0 & DES0_OWN) == 0));
      if (DmaDone) {
        break;
      }
    }
    KeStallExecutionProcessor (10);
  }

  Host->LastRintSts = Rint;
  Host->LastIdSts   = IdSts;

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE);
  DwWrite32 (Host, DWMMC_BMOD, 0u);
  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);

  if (((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) ||
      ((IdSts & IDSTS_ERR) != 0) || ((Rint & RINTSTS_DTO) == 0) || !DmaDone) {
    return ((Rint & (RINTSTS_RTO | RINTSTS_DRTO)) != 0) ? STATUS_IO_TIMEOUT : STATUS_DEVICE_DATA_ERROR;
  }

  *Value = (ULONG)Host->DmaBuf[0] |
           ((ULONG)Host->DmaBuf[1] << 8) |
           ((ULONG)Host->DmaBuf[2] << 16) |
           ((ULONG)Host->DmaBuf[3] << 24);
  return STATUS_SUCCESS;
}
