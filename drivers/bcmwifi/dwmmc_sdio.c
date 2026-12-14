/** @file
  Synopsys DesignWare MMC (dw_mmc1) SDIO low-level transport for Milestone J1b/J2.

  Implements polled command execution (CMD0/3/5/7/52), CPU PIO small transfers
  (CMD53 <= 64B via FIFO at +0x200), and multi-descriptor 32-bit IDMAC transfers
  (CMD53 byte or block mode up to 64 KiB) on Exynos 5420 dw_mmc1.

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
#define DWMMC_VERID         0x06Cu
#define DWMMC_HCON          0x070u
#define DWMMC_UHS_REG       0x074u
#define DWMMC_BMOD          0x080u
#define DWMMC_PLDMND        0x084u
#define DWMMC_DBADDR        0x088u
#define DWMMC_IDSTS         0x08Cu
#define DWMMC_IDINTEN       0x090u
#define DWMMC_CLKSEL        0x09Cu
#define DWMMC_CDTHRCTL      0x100u
#define DWMMC_FIFO_BASE     0x200u

#define DWMMC_FIFO_DEPTH    64u
#define DWMMC_DMA_POOL_PAGES (1u + DW_SDIO_MAX_DESCS)  // 1 desc page + 16 x 4 KiB bounce pages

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
#define CMD_WR              (1u << 10)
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

#define STATUS_FIFO_EMPTY   (1u << 2)
#define STATUS_FIFO_FULL    (1u << 3)
#define STATUS_DATA_BUSY    (1u << 9)
#define STATUS_FIFO_COUNT(s) (((s) >> 17) & 0x1FFFu)

#define BMOD_SWRESET        (1u << 0)
#define BMOD_FB             (1u << 1)
#define BMOD_DE             (1u << 7)

#define IDSTS_TI            (1u << 0)
#define IDSTS_RI            (1u << 1)
#define IDSTS_FBE           (1u << 2)
#define IDSTS_DU            (1u << 4)
#define IDSTS_CES           (1u << 5)
#define IDSTS_NIS           (1u << 8)
#define IDSTS_AIS           (1u << 9)
#define IDSTS_ERR           (IDSTS_FBE | IDSTS_DU | IDSTS_CES)
#define IDSTS_ALL           0x3FFu

#define DES0_DIC            (1u << 1)
#define DES0_LD             (1u << 2)
#define DES0_FD             (1u << 3)
#define DES0_CH             (1u << 4)
#define DES0_OWN            (1u << 31)

#define DWMMC_SDR_TIMING    0x03040000u
#define DWMMC_TIMEOUT_US    200000u
#define DWMMC_DATA_TMO_US   1000000u
#define DWMMC_FIFOTH_SMALL  ((0u << 28) | (0u << 16) | (DWMMC_FIFO_DEPTH / 2u))
#define DWMMC_FIFOTH_BURST  ((2u << 28) | (((DWMMC_FIFO_DEPTH / 2u) - 1u) << 16) | (DWMMC_FIFO_DEPTH / 2u))

static __inline VOID
DwDsb (
  VOID
  )
{
  __asm__ volatile ("dsb" ::: "memory");
}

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
  Pool = MmAllocateContiguousMemorySpecifyCache (
           DWMMC_DMA_POOL_PAGES * PAGE_SIZE,
           Low,
           High,
           Skip,
           MmNonCached
           );
  if (Pool == NULL) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory (Pool, DWMMC_DMA_POOL_PAGES * PAGE_SIZE);
  DwDsb ();

  // Page 0 holds IDMAC descriptors; pages 1..16 hold the 64 KiB DMA bounce buffer.
  Host->DmaDesc     = (volatile DW_IDMAC_DESC *)Pool;
  Host->DmaDescPhys = (ULONG)MmGetPhysicalAddress (Pool).LowPart;
  Host->DmaBuf      = (volatile UCHAR *)Pool + PAGE_SIZE;
  Host->DmaBufPhys  = Host->DmaDescPhys + PAGE_SIZE;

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
  DwWrite32 (Host, DWMMC_BMOD, 0u);

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_INTMASK, 0u);
  DwWrite32 (Host, DWMMC_IDINTEN, 0u);
  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);
  DwWrite32 (Host, DWMMC_TMOUT, 0xFFFFFFFFu);
  DwWrite32 (Host, DWMMC_FIFOTH, DWMMC_FIFOTH_BURST);
  DwWrite32 (Host, DWMMC_CLKSEL, DWMMC_SDR_TIMING);
  DwWrite32 (Host, DWMMC_CDTHRCTL, 0u);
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
    MmFreeContiguousMemorySpecifyCache ((PVOID)Host->DmaDesc, DWMMC_DMA_POOL_PAGES * PAGE_SIZE, MmNonCached);
    Host->DmaDesc = NULL;
    Host->DmaBuf  = NULL;
  }
}

VOID
DwSdioGetHwInfo (
  IN  PDW_SDIO_HOST  Host,
  OUT PULONG         VerId OPTIONAL,
  OUT PULONG         Hcon OPTIONAL
  )
{
  if (VerId != NULL) {
    *VerId = DwRead32 (Host, DWMMC_VERID);
  }
  if (Hcon != NULL) {
    *Hcon = DwRead32 (Host, DWMMC_HCON);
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
DwSdioCmd53PioEx (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     BOOLEAN        BlockMode,
  IN     BOOLEAN        IncAddr,
  IN     ULONG          Addr,
  IN OUT PVOID          Buf,
  IN     ULONG          Len,
  IN     ULONG          BlockSize
  )
{
  NTSTATUS  Status;
  ULONG     BlkSiz;
  ULONG     CmdCount;
  ULONG     Arg;
  ULONG     CmdFlags;
  ULONG     Elapsed;
  ULONG     Rint;
  ULONG     Sts;
  ULONG     Resp;
  ULONG     WordsTotal;
  ULONG     WordsDone;
  ULONG     Word;
  PUCHAR    Bytes = (PUCHAR)Buf;
  ULONG     Idx;

  if ((Buf == NULL) || (Len == 0u) || (Len > DW_SDIO_MAX_PIO_BYTES)) {
    return STATUS_INVALID_PARAMETER;
  }

  if (BlockMode) {
    if ((BlockSize == 0u) || (BlockSize > 512u) || ((Len % BlockSize) != 0u)) {
      return STATUS_INVALID_PARAMETER;
    }
    CmdCount = Len / BlockSize;
    if (CmdCount > 511u) {
      return STATUS_INVALID_PARAMETER;
    }
    BlkSiz = BlockSize;
  } else {
    if (Len > 512u) {
      return STATUS_INVALID_PARAMETER;
    }
    CmdCount = (Len == 512u) ? 0u : Len;
    BlkSiz   = Len;
  }

  Status = DwWaitDataNotBusy (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Status = DwResetFifoAndDma (Host);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE);
  DwWrite32 (Host, DWMMC_BMOD, 0u);
  DwWrite32 (Host, DWMMC_TMOUT, 0xFFFFFFFFu);
  DwWrite32 (Host, DWMMC_FIFOTH, (Len < 512u) ? DWMMC_FIFOTH_SMALL : DWMMC_FIFOTH_BURST);
  DwWrite32 (Host, DWMMC_BLKSIZ, BlkSiz);
  DwWrite32 (Host, DWMMC_BYTCNT, Len);
  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);

  Arg = SDIO_CMD53_ARG (Write, Func, BlockMode, IncAddr, Addr, CmdCount);
  CmdFlags = SDIO_CMD_RW_EXTENDED | CMD_START | CMD_USE_HOLD_REG |
             CMD_RESP_EXP | CMD_CHECK_CRC | CMD_DATA_EXP | CMD_WAIT_PRVDATA;
  if (Write) {
    CmdFlags |= CMD_WR;
  }

  DwWrite32 (Host, DWMMC_CMDARG, Arg);
  DwWrite32 (Host, DWMMC_CMD, CmdFlags);

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      break;
    }
    KeStallExecutionProcessor (5);
  }

  WordsTotal = (Len + 3u) / 4u;
  WordsDone  = 0u;
  Rint       = 0u;
  Sts        = 0u;

  for (Elapsed = 0; Elapsed < DWMMC_DATA_TMO_US; Elapsed += 1u) {
    Rint = DwRead32 (Host, DWMMC_RINTSTS);
    Sts  = DwRead32 (Host, DWMMC_STATUS);

    if ((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) {
      break;
    }

    if (Write) {
      while ((WordsDone < WordsTotal) && ((DwRead32 (Host, DWMMC_STATUS) & STATUS_FIFO_FULL) == 0)) {
        ULONG  Offset = WordsDone * 4u;
        Word = (ULONG)Bytes[Offset];
        if ((Offset + 1u) < Len) { Word |= (ULONG)Bytes[Offset + 1u] << 8; }
        if ((Offset + 2u) < Len) { Word |= (ULONG)Bytes[Offset + 2u] << 16; }
        if ((Offset + 3u) < Len) { Word |= (ULONG)Bytes[Offset + 3u] << 24; }
        DwWrite32 (Host, DWMMC_FIFO_BASE, Word);
        WordsDone++;
      }
      if (((Rint & RINTSTS_DTO) != 0) && (WordsDone == WordsTotal)) {
        break;
      }
    } else {
      while ((WordsDone < WordsTotal) && (STATUS_FIFO_COUNT (DwRead32 (Host, DWMMC_STATUS)) > 0u)) {
        ULONG  Offset = WordsDone * 4u;
        Word = DwRead32 (Host, DWMMC_FIFO_BASE);
        for (Idx = 0; (Idx < 4u) && ((Offset + Idx) < Len); Idx++) {
          Bytes[Offset + Idx] = (UCHAR)((Word >> (Idx * 8u)) & 0xFFu);
        }
        WordsDone++;
      }
      if (((Rint & RINTSTS_DTO) != 0) && (WordsDone == WordsTotal)) {
        break;
      }
    }

    if ((Rint & RINTSTS_DTO) == 0) {
      KeStallExecutionProcessor (1);
    }
  }

  if (!Write) {
    while ((WordsDone < WordsTotal) && (STATUS_FIFO_COUNT (DwRead32 (Host, DWMMC_STATUS)) > 0u)) {
      ULONG  Offset = WordsDone * 4u;
      Word = DwRead32 (Host, DWMMC_FIFO_BASE);
      for (Idx = 0; (Idx < 4u) && ((Offset + Idx) < Len); Idx++) {
        Bytes[Offset + Idx] = (UCHAR)((Word >> (Idx * 8u)) & 0xFFu);
      }
      WordsDone++;
    }
  }

  Rint |= DwRead32 (Host, DWMMC_RINTSTS);
  Sts   = DwRead32 (Host, DWMMC_STATUS);
  Resp  = DwRead32 (Host, DWMMC_RESP0);

  Host->LastRintSts = Rint;
  Host->LastIdSts   = 0u;
  Host->LastDes0    = WordsDone;
  Host->LastStatus  = Sts;
  Host->LastResp0   = Resp;

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);

  if ((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) {
    return ((Rint & (RINTSTS_RTO | RINTSTS_DRTO)) != 0) ? STATUS_IO_TIMEOUT : STATUS_DEVICE_DATA_ERROR;
  }
  if ((Resp & SDIO_R5_ERR_FLAGS) != 0) {
    return STATUS_UNSUCCESSFUL;
  }
  if (((Rint & RINTSTS_DTO) == 0) || (WordsDone < WordsTotal)) {
    return STATUS_IO_TIMEOUT;
  }
  if (Write) {
    return DwWaitDataNotBusy (Host);
  }
  return STATUS_SUCCESS;
}

NTSTATUS
DwSdioCmd53Pio (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     BOOLEAN        IncAddr,
  IN     ULONG          Addr,
  IN OUT PVOID          Buf,
  IN     ULONG          Len
  )
{
  return DwSdioCmd53PioEx (Host, Write, Func, FALSE, IncAddr, Addr, Buf, Len, Len);
}

NTSTATUS
DwSdioCmd53Dma (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     BOOLEAN        BlockMode,
  IN     BOOLEAN        IncAddr,
  IN     ULONG          Addr,
  IN OUT PVOID          Buf,
  IN     ULONG          Len,
  IN     ULONG          BlockSize
  )
{
  NTSTATUS  Status;
  ULONG     Count;
  ULONG     Left;
  ULONG     Idx;
  ULONG     BlkSiz;
  ULONG     CmdCount;
  ULONG     Arg;
  ULONG     CmdFlags;
  ULONG     Elapsed;
  ULONG     Rint;
  ULONG     IdSts;
  ULONG     DoneBit;
  ULONG     Resp;
  BOOLEAN   DmaDone;
  volatile DW_IDMAC_DESC  *Desc;
  volatile DW_IDMAC_DESC  *LastDesc;

  if ((Host->DmaDesc == NULL) || (Host->DmaBuf == NULL) || (Buf == NULL) ||
      (Len == 0u) || (Len > DW_SDIO_MAX_DMA_BYTES)) {
    return STATUS_INVALID_PARAMETER;
  }

  if (BlockMode) {
    if ((BlockSize == 0u) || (BlockSize > 512u) || ((Len % BlockSize) != 0u)) {
      return STATUS_INVALID_PARAMETER;
    }
    CmdCount = Len / BlockSize;
    if (CmdCount > 511u) {
      return STATUS_INVALID_PARAMETER;
    }
    BlkSiz = BlockSize;
  } else {
    if (Len > 512u) {
      return STATUS_INVALID_PARAMETER;
    }
    CmdCount = (Len == 512u) ? 0u : Len;
    BlkSiz   = Len;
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

  if (Write) {
    RtlCopyMemory ((PVOID)Host->DmaBuf, Buf, Len);
  } else {
    RtlZeroMemory ((PVOID)Host->DmaBuf, Len);
  }

  Count = (Len + DW_SDIO_DESC_BUF_BYTES - 1u) / DW_SDIO_DESC_BUF_BYTES;
  Left  = Len;
  for (Idx = 0; Idx < Count; Idx++) {
    ULONG  Chunk = (Left > DW_SDIO_DESC_BUF_BYTES) ? DW_SDIO_DESC_BUF_BYTES : Left;
    Desc = &Host->DmaDesc[Idx];
    Desc->Des0 = DES0_OWN | DES0_DIC | DES0_CH | ((Idx == 0u) ? DES0_FD : 0u);
    Desc->Des1 = Chunk;
    Desc->Des2 = Host->DmaBufPhys + (Idx * DW_SDIO_DESC_BUF_BYTES);
    Desc->Des3 = Host->DmaDescPhys + ((Idx + 1u) * sizeof (DW_IDMAC_DESC));
    Left -= Chunk;
  }
  LastDesc = &Host->DmaDesc[Count - 1u];
  LastDesc->Des0 &= ~(DES0_CH | DES0_DIC);
  LastDesc->Des0 |= DES0_LD;
  LastDesc->Des3  = 0u;
  DwDsb ();

  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);
  DwWrite32 (Host, DWMMC_IDINTEN, IDSTS_TI | IDSTS_RI | IDSTS_ERR | IDSTS_NIS | IDSTS_AIS);
  DwWrite32 (Host, DWMMC_DBADDR, Host->DmaDescPhys);
  DwWrite32 (Host, DWMMC_TMOUT, 0xFFFFFFFFu);
  DwWrite32 (Host, DWMMC_BLKSIZ, BlkSiz);
  // DwMmcHcDxe rule: small transfers (<512B) MUST use MSIZE=1 / RX_WMARK=0 (1 word)
  // so IDMAC drains the RX FIFO even when only 1 word arrives.
  DwWrite32 (Host, DWMMC_FIFOTH, (Len < 512u) ? DWMMC_FIFOTH_SMALL : DWMMC_FIFOTH_BURST);
  DwWrite32 (Host, DWMMC_BYTCNT, Len);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE | CTRL_USE_IDMAC);
  DwWrite32 (Host, DWMMC_BMOD, BMOD_FB | BMOD_DE);
  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_PLDMND, 1u);

  Arg = SDIO_CMD53_ARG (Write, Func, BlockMode, IncAddr, Addr, CmdCount);
  CmdFlags = SDIO_CMD_RW_EXTENDED | CMD_START | CMD_USE_HOLD_REG |
             CMD_RESP_EXP | CMD_CHECK_CRC | CMD_DATA_EXP | CMD_WAIT_PRVDATA;
  if (Write) {
    CmdFlags |= CMD_WR;
  }
  DwWrite32 (Host, DWMMC_CMDARG, Arg);
  DwWrite32 (Host, DWMMC_CMD, CmdFlags);

  for (Elapsed = 0; Elapsed < DWMMC_TIMEOUT_US; Elapsed += 5) {
    if ((DwRead32 (Host, DWMMC_CMD) & CMD_START) == 0) {
      break;
    }
    KeStallExecutionProcessor (5);
  }

  DoneBit = Write ? IDSTS_TI : IDSTS_RI;
  Rint    = 0u;
  IdSts   = 0u;
  DmaDone = FALSE;
  for (Elapsed = 0; Elapsed < DWMMC_DATA_TMO_US; Elapsed += 10) {
    Rint  = DwRead32 (Host, DWMMC_RINTSTS);
    IdSts = DwRead32 (Host, DWMMC_IDSTS);
    if (((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) || ((IdSts & IDSTS_ERR) != 0)) {
      break;
    }
    if ((Rint & RINTSTS_DTO) != 0) {
      DwDsb ();
      DmaDone = (((IdSts & DoneBit) != 0) || ((LastDesc->Des0 & DES0_OWN) == 0));
      if (DmaDone) {
        break;
      }
    }
    KeStallExecutionProcessor (10);
  }

  DwDsb ();
  Host->LastRintSts = Rint;
  Host->LastIdSts   = IdSts;
  Host->LastDes0    = LastDesc->Des0;
  Host->LastStatus  = DwRead32 (Host, DWMMC_STATUS);
  Resp              = DwRead32 (Host, DWMMC_RESP0);
  Host->LastResp0   = Resp;

  DwWrite32 (Host, DWMMC_RINTSTS, RINTSTS_ALL);
  DwWrite32 (Host, DWMMC_CTRL, CTRL_INT_ENABLE);
  DwWrite32 (Host, DWMMC_BMOD, 0u);
  DwWrite32 (Host, DWMMC_IDINTEN, 0u);
  DwWrite32 (Host, DWMMC_IDSTS, IDSTS_ALL);

  if (((Rint & (RINTSTS_CMD_ERR | RINTSTS_DATA_ERR)) != 0) ||
      ((IdSts & IDSTS_ERR) != 0) || ((Rint & RINTSTS_DTO) == 0) || !DmaDone) {
    return ((Rint & (RINTSTS_RTO | RINTSTS_DRTO)) != 0) ? STATUS_IO_TIMEOUT : STATUS_DEVICE_DATA_ERROR;
  }
  if ((Resp & SDIO_R5_ERR_FLAGS) != 0) {
    return STATUS_UNSUCCESSFUL;
  }

  if (Write) {
    return DwWaitDataNotBusy (Host);
  }
  RtlCopyMemory (Buf, (const VOID *)Host->DmaBuf, Len);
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
  UCHAR     Buf[4];
  NTSTATUS  Status;

  if (Value == NULL) {
    return STATUS_INVALID_PARAMETER;
  }
  Status = DwSdioCmd53Pio (Host, FALSE, Func, TRUE, Addr, Buf, 4u);
  if (NT_SUCCESS (Status)) {
    *Value = (ULONG)Buf[0] | ((ULONG)Buf[1] << 8) | ((ULONG)Buf[2] << 16) | ((ULONG)Buf[3] << 24);
  }
  return Status;
}

NTSTATUS
DwSdioCmd53Write4 (
  IN PDW_SDIO_HOST  Host,
  IN UCHAR          Func,
  IN ULONG          Addr,
  IN ULONG          Value
  )
{
  UCHAR  Buf[4];

  Buf[0] = (UCHAR)(Value & 0xFFu);
  Buf[1] = (UCHAR)((Value >> 8) & 0xFFu);
  Buf[2] = (UCHAR)((Value >> 16) & 0xFFu);
  Buf[3] = (UCHAR)((Value >> 24) & 0xFFu);
  return DwSdioCmd53Pio (Host, TRUE, Func, TRUE, Addr, Buf, 4u);
}

NTSTATUS
DwSdioCmd53DmaRead4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  OUT PULONG         Value
  )
{
  UCHAR     Buf[4];
  NTSTATUS  Status;

  if (Value == NULL) {
    return STATUS_INVALID_PARAMETER;
  }
  Status = DwSdioCmd53Dma (Host, FALSE, Func, FALSE, TRUE, Addr, Buf, 4u, 4u);
  if (NT_SUCCESS (Status)) {
    *Value = (ULONG)Buf[0] | ((ULONG)Buf[1] << 8) | ((ULONG)Buf[2] << 16) | ((ULONG)Buf[3] << 24);
  }
  return Status;
}

NTSTATUS
DwSdioCmd53DmaWrite4 (
  IN PDW_SDIO_HOST  Host,
  IN UCHAR          Func,
  IN ULONG          Addr,
  IN ULONG          Value
  )
{
  UCHAR  Buf[4];

  Buf[0] = (UCHAR)(Value & 0xFFu);
  Buf[1] = (UCHAR)((Value >> 8) & 0xFFu);
  Buf[2] = (UCHAR)((Value >> 16) & 0xFFu);
  Buf[3] = (UCHAR)((Value >> 24) & 0xFFu);
  return DwSdioCmd53Dma (Host, TRUE, Func, FALSE, TRUE, Addr, Buf, 4u, 4u);
}
