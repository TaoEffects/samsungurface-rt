/** @file
  Minimal Synopsys DesignWare MMC (dw_mmc1) SDIO host interface for Windows RT 8.1.

  Register offsets and hardware quirks match firmware/Exynos5420Pkg/Drivers/DwMmcHcDxe/DwMmcHcDxe.c
  and drivers/exynossd/exynossd.c.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __DWMMC_SDIO_H__
#define __DWMMC_SDIO_H__

#include <ntddk.h>

#define DW_SDIO_MAX_DMA_BYTES   65536u
#define DW_SDIO_DESC_BUF_BYTES  4096u
#define DW_SDIO_MAX_DESCS       (DW_SDIO_MAX_DMA_BYTES / DW_SDIO_DESC_BUF_BYTES)
#define DW_SDIO_MAX_PIO_BYTES   32768u

typedef struct {
  ULONG  Des0;
  ULONG  Des1;
  ULONG  Des2;
  ULONG  Des3;
} DW_IDMAC_DESC;

typedef struct _DW_SDIO_HOST {
  PUCHAR                   Base;
  ULONG                    SourceClockHz;
  volatile DW_IDMAC_DESC   *DmaDesc;
  volatile UCHAR           *DmaBuf;
  ULONG                    DmaDescPhys;
  ULONG                    DmaBufPhys;
  ULONG                    LastRintSts;
  ULONG                    LastIdSts;
  ULONG                    LastDes0;
  ULONG                    LastStatus;
  ULONG                    LastResp0;
} DW_SDIO_HOST, *PDW_SDIO_HOST;

NTSTATUS
DwSdioInit (
  OUT PDW_SDIO_HOST  Host,
  IN  PUCHAR         Base,
  IN  ULONG          SourceClockHz
  );

VOID
DwSdioCleanup (
  IN OUT PDW_SDIO_HOST  Host
  );

VOID
DwSdioGetHwInfo (
  IN  PDW_SDIO_HOST  Host,
  OUT PULONG         VerId OPTIONAL,
  OUT PULONG         Hcon OPTIONAL
  );

NTSTATUS
DwSdioSetClock (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          TargetHz
  );

VOID
DwSdioSetBusWidth (
  IN PDW_SDIO_HOST  Host,
  IN ULONG          Bits
  );

NTSTATUS
DwSdioSendCmd (
  IN  PDW_SDIO_HOST  Host,
  IN  ULONG          CmdIndex,
  IN  ULONG          Arg,
  IN  BOOLEAN        WaitResp,
  IN  BOOLEAN        CheckCrc,
  IN  BOOLEAN        IsInit,
  OUT PULONG         Resp0 OPTIONAL
  );

NTSTATUS
DwSdioCmd52 (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     ULONG          Addr,
  IN OUT PUCHAR         Data,
  OUT    PUCHAR         R5Flags OPTIONAL
  );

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
  );

NTSTATUS
DwSdioCmd53Pio (
  IN     PDW_SDIO_HOST  Host,
  IN     BOOLEAN        Write,
  IN     UCHAR          Func,
  IN     BOOLEAN        IncAddr,
  IN     ULONG          Addr,
  IN OUT PVOID          Buf,
  IN     ULONG          Len
  );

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
  );

NTSTATUS
DwSdioCmd53Read4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  OUT PULONG         Value
  );

NTSTATUS
DwSdioCmd53Write4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  IN  ULONG          Value
  );

NTSTATUS
DwSdioCmd53DmaRead4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  OUT PULONG         Value
  );

NTSTATUS
DwSdioCmd53DmaWrite4 (
  IN  PDW_SDIO_HOST  Host,
  IN  UCHAR          Func,
  IN  ULONG          Addr,
  IN  ULONG          Value
  );

#endif // __DWMMC_SDIO_H__
