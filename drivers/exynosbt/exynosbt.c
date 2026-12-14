/** @file
  Exynos 5420 UART0 + Broadcom BCM4354 Bluetooth B1/B2 driver (SM-T700).

  B1: UART0 115200 bps (24 MHz clk_xtal) + BT_EN/BT_WAKE/HOST_WAKE + HCI_Reset.
  B2: Load \SystemRoot\System32\drivers\bcm4350.hcd (ZwCreateFile/ZwReadFile),
      0xFC2E Download_Minidriver -> .hcd HCI records -> 0xFC4E Launch_RAM,
      verify post-patch version, then 0xFC18 Update_UART_Baud_Rate (3 Mbps)
      with CMU PLL clock + UBRDIV/UFRACVAL switch and verification.
  B3: Hands off live 3 Mbps UART0 to exynosbt_bthx.c (IRQ + MS_BTHX_BTHMINI).

  Zero PMIC/voltage writes. Strictly masked GPG0(7) and GPA0(0..3).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#define OSLOG_GLOBAL
#include "exynosbt.h"

DRIVER_INITIALIZE                     DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD             BtDeviceAdd;
EVT_WDF_DRIVER_UNLOAD                 BtDriverUnload;
EVT_WDF_DEVICE_PREPARE_HARDWARE       BtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE       BtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY               BtD0Entry;
EVT_WDF_DEVICE_D0_EXIT                BtD0Exit;
EVT_WDF_WORKITEM                      BtProbeWorkItem;

static PUCHAR
MapPage (ULONG Pa)
{
  PHYSICAL_ADDRESS Addr;

  Addr.QuadPart = Pa;
  return (PUCHAR)MmMapIoSpace (Addr, PAGE_SIZE, MmNonCached);
}

static VOID
SleepMs (ULONG Ms)
{
  LARGE_INTEGER Interval;

  Interval.QuadPart = -(LONGLONG)Ms * 10000LL;
  KeDelayExecutionThread (KernelMode, FALSE, &Interval);
}

static BOOLEAN
QueryRegDwordPath (PCWSTR PathStr, PCWSTR ValueName, ULONG *Out)
{
  UNICODE_STRING KeyPath;
  UNICODE_STRING ValName;
  OBJECT_ATTRIBUTES Oa;
  HANDLE Key = NULL;
  UCHAR Buf[sizeof (KEY_VALUE_PARTIAL_INFORMATION) + 16];
  PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buf;
  ULONG ResultLen = 0;
  NTSTATUS Status;

  RtlInitUnicodeString (&KeyPath, PathStr);
  InitializeObjectAttributes (&Oa, &KeyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  Status = ZwOpenKey (&Key, KEY_READ, &Oa);
  if (!NT_SUCCESS (Status)) {
    return FALSE;
  }

  RtlInitUnicodeString (&ValName, ValueName);
  Status = ZwQueryValueKey (Key, &ValName, KeyValuePartialInformation,
                            Info, sizeof (Buf), &ResultLen);
  ZwClose (Key);
  if (NT_SUCCESS (Status) && Info->Type == REG_DWORD && Info->DataLength == sizeof (ULONG)) {
    RtlCopyMemory (Out, Info->Data, sizeof (ULONG));
    return TRUE;
  }
  return FALSE;
}

static ULONG
ReadParamDword (WDFDEVICE Device, PCWSTR Name, ULONG DefaultVal)
{
  WDFKEY Key = NULL;
  UNICODE_STRING ValueName;
  ULONG Value = DefaultVal;

  if (QueryRegDwordPath (
          L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\exynosbt\\Parameters",
          Name, &Value)) {
    return Value;
  }
  if (NT_SUCCESS (WdfDeviceOpenRegistryKey (Device, PLUGPLAY_REGKEY_DRIVER,
                                            KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
    RtlInitUnicodeString (&ValueName, Name);
    (VOID)WdfRegistryQueryULong (Key, &ValueName, &Value);
    WdfRegistryClose (Key);
  }
  return Value;
}

static VOID
FormatHex (const UCHAR *Buf, ULONG Len, ULONG MaxBytes, char *Out, ULONG OutSize)
{
  ULONG Count = (Len < MaxBytes) ? Len : MaxBytes;
  ULONG Pos = 0;
  ULONG i;
  static const char Hex[] = "0123456789abcdef";

  if (OutSize == 0u) {
    return;
  }
  for (i = 0; i < Count && (Pos + 3u) < OutSize; i++) {
    if (i > 0u) {
      Out[Pos++] = ' ';
    }
    Out[Pos++] = Hex[(Buf[i] >> 4) & 0xFu];
    Out[Pos++] = Hex[Buf[i] & 0xFu];
  }
  if (Len > Count && (Pos + 4u) < OutSize) {
    Out[Pos++] = '.';
    Out[Pos++] = '.';
    Out[Pos++] = '.';
  }
  Out[Pos] = '\0';
}

static ULONG
ReadPllHz (PUCHAR Cmu, ULONG Con0Offset)
{
  ULONG Reg = Read32 (Cmu, Con0Offset);
  ULONG Mdiv, Pdiv, Sdiv;

  if ((Reg & (1u << 31)) == 0u) {
    return 0u;
  }
  Mdiv = (Reg >> 16) & 0x3FFu;
  Pdiv = (Reg >> 8) & 0x3Fu;
  Sdiv = Reg & 0x7u;
  if (Pdiv == 0u) {
    return 0u;
  }
  return (ULONG)(((ULONGLONG)XXTI_HZ * Mdiv) / (Pdiv << Sdiv));
}

typedef struct {
  ULONG Sel;
  ULONG Ratio;
  ULONG SclkHz;
  ULONG UbrDiv;
  ULONG UfracVal;
  ULONG ActualBaud;
  ULONG ErrPermille;
} UART_CLK_PLAN;

static BOOLEAN
SelectFastUartClock (PUCHAR Cmu, ULONG TargetBaud, UART_CLK_PLAN *OutPlan)
{
  // exynos5420_clkset_group indices: 1=cpll, 2=dpll, 3=mpll, 4=spll.
  static const struct {
    ULONG Sel;
    ULONG Con0;
    ULONG Top6Bit;
  } Cands[] = {
    { 2u, CLK_DPLL_CON0, 24u },
    { 1u, CLK_CPLL_CON0, 28u },
    { 4u, CLK_SPLL_CON0, 8u  },
    { 3u, CLK_MPLL_CON0, 0u  },
  };
  ULONG Top6 = Read32 (Cmu, CLKSRC_TOP6);
  ULONG BestDiff = 0xFFFFFFFFu;
  ULONG i, Ratio;
  BOOLEAN Found = FALSE;

  RtlZeroMemory (OutPlan, sizeof (*OutPlan));
  for (i = 0; i < ARRAYSIZE (Cands); i++) {
    ULONG Fout;
    if ((Top6 & (1u << Cands[i].Top6Bit)) == 0u) {
      continue;   // mux still on 24 MHz bypass
    }
    Fout = ReadPllHz (Cmu, Cands[i].Con0);
    if (Fout == 0u) {
      continue;
    }
    for (Ratio = 0; Ratio < 16u; Ratio++) {
      ULONG Sclk = Fout / (Ratio + 1u);
      ULONG Div16, UbrDiv, Ufrac, Actual, Diff;
      if (Sclk < (16u * TargetBaud)) {
        break;
      }
      Div16 = (Sclk + (TargetBaud / 2u)) / TargetBaud;
      if (Div16 < 16u) {
        Div16 = 16u;
      }
      if ((Div16 / 16u) > 0x10000u) {
        continue;
      }
      UbrDiv = (Div16 / 16u) - 1u;
      Ufrac  = Div16 & 0xFu;
      Actual = Sclk / Div16;
      Diff   = (Actual > TargetBaud) ? (Actual - TargetBaud) : (TargetBaud - Actual);
      if (Diff < BestDiff) {
        BestDiff              = Diff;
        OutPlan->Sel          = Cands[i].Sel;
        OutPlan->Ratio        = Ratio;
        OutPlan->SclkHz       = Sclk;
        OutPlan->UbrDiv       = UbrDiv;
        OutPlan->UfracVal     = Ufrac;
        OutPlan->ActualBaud   = Actual;
        OutPlan->ErrPermille  = (ULONG)(((ULONGLONG)Diff * 1000u) / TargetBaud);
        Found = TRUE;
        if (Diff == 0u) {
          return TRUE;
        }
      }
    }
  }
  return Found && (OutPlan->ErrPermille <= 20u);
}

static VOID
SetUartMuxAndDiv (PUCHAR Cmu, ULONG Sel, ULONG Ratio)
{
  Field32 (Cmu, CLKGATE_IP_PERIC, UART0_GATE_BIT, UART0_GATE_BIT);
  Field32 (Cmu, CLKSRC_PERIC0, UART0_SRC_MASK, (Sel << UART0_SRC_SHIFT));
  Field32 (Cmu, CLKDIV_PERIC0, UART0_DIV_MASK, (Ratio << UART0_DIV_SHIFT));
  Field32 (Cmu, CLKSRC_MASK_PERIC0, UART0_MASK_BIT, UART0_MASK_BIT);
  KeStallExecutionProcessor (200);
}

static VOID
UartConfigure (PUCHAR Uart, ULONG SclkHz, ULONG Baud, BOOLEAN UseAfc)
{
  ULONG Div16, UbrDiv, UfracVal, Timeout;

  Write32 (Uart, UART_UINTM, UART_INT_ALL);
  Write32 (Uart, UART_UINTP, UART_INT_ALL);
  Write32 (Uart, UART_ULCON, ULCON_8N1);
  Write32 (Uart, UART_UCON, UCON_POLL_RXTX);

  Div16 = (SclkHz + (Baud / 2u)) / Baud;
  if (Div16 < 16u) {
    Div16 = 16u;
  }
  UbrDiv   = (Div16 / 16u) - 1u;
  UfracVal = Div16 & 0xFu;
  Write32 (Uart, UART_UBRDIV, UbrDiv);
  Write32 (Uart, UART_UFRACVAL, UfracVal);

  Write32 (Uart, UART_UFCON, UFCON_FIFO_EN | UFCON_RESET_RX | UFCON_RESET_TX);
  for (Timeout = 0; Timeout < 500u; Timeout++) {
    if ((Read32 (Uart, UART_UFCON) & (UFCON_RESET_RX | UFCON_RESET_TX)) == 0u) {
      break;
    }
    KeStallExecutionProcessor (10);
  }
  Write32 (Uart, UART_UFCON, UFCON_FIFO_EN);
  Write32 (Uart, UART_UMCON, UseAfc ? UMCON_AFC_EN : UMCON_RTS_LOW);

  while (UartRxCount (Uart) != 0u) {
    (VOID)Read32 (Uart, UART_UERSTAT);
    (VOID)Read8 (Uart, UART_URXH);
  }
  (VOID)Read32 (Uart, UART_UERSTAT);
}

static ULONG
UartDrainGarbage (PUCHAR Uart, UCHAR *Dump, ULONG DumpCap)
{
  ULONG Count = 0;
  ULONG Guard = 1024u;

  while (Guard-- > 0u && UartRxCount (Uart) != 0u) {
    (VOID)Read32 (Uart, UART_UERSTAT);
    {
      UCHAR Byte = Read8 (Uart, UART_URXH);
      if (Count < DumpCap && Dump != NULL) {
        Dump[Count] = Byte;
      }
      Count++;
    }
  }
  return Count;
}

static BOOLEAN
UartWriteBytes (PUCHAR Uart, const UCHAR *Data, ULONG Len, ULONG TimeoutMs)
{
  ULONG i;
  ULONG ElapsedUs = 0;
  ULONG LimitUs = TimeoutMs * 1000u;

  for (i = 0; i < Len; i++) {
    while ((Read32 (Uart, UART_UFSTAT) & UFSTAT_TX_FULL) != 0u) {
      if (ElapsedUs >= LimitUs) {
        return FALSE;
      }
      KeStallExecutionProcessor (20);
      ElapsedUs += 20u;
    }
    Write8 (Uart, UART_UTXH, Data[i]);
  }

  while ((Read32 (Uart, UART_UTRSTAT) & UTRSTAT_TXE) == 0u) {
    if (ElapsedUs >= LimitUs) {
      return FALSE;
    }
    KeStallExecutionProcessor (20);
    ElapsedUs += 20u;
  }
  return TRUE;
}

static BOOLEAN
UartReadByte (PUCHAR Uart, UCHAR *Out, ULONG TimeoutMs, volatile LONG *StopReq)
{
  ULONG WaitedUs = 0;
  ULONG LimitUs = TimeoutMs * 1000u;

  for (;;) {
    if (UartRxCount (Uart) != 0u) {
      ULONG Err = Read32 (Uart, UART_UERSTAT);
      *Out = Read8 (Uart, UART_URXH);
      if ((Err & 0x0Fu) != 0u) {
        TRACE_BT ("UART UERSTAT=%02lx byte=%02x", Err, *Out);
      }
      return TRUE;
    }
    if (*StopReq != 0 || WaitedUs >= LimitUs) {
      return FALSE;
    }
    if (WaitedUs < 2000u) {
      KeStallExecutionProcessor (20);
      WaitedUs += 20u;
    } else {
      SleepMs (1);
      WaitedUs += 1000u;
    }
  }
}

static BOOLEAN
HciReadEvent (
  PUCHAR Uart,
  UCHAR *Buf,
  ULONG BufCap,
  ULONG *OutLen,
  ULONG TimeoutMs,
  volatile LONG *StopReq
  )
{
  UCHAR Byte = 0;
  ULONG ParamLen;
  ULONG Total = 0;
  ULONG i;

  *OutLen = 0;
  for (;;) {
    if (!UartReadByte (Uart, &Byte, TimeoutMs, StopReq)) {
      return FALSE;
    }
    if (Byte == HCI_PKT_EVT) {
      break;
    }
    TRACE_BT ("skip non-evt H4=0x%02x", Byte);
  }

  if (Total < BufCap) {
    Buf[Total] = Byte;
  }
  Total++;

  for (i = 0; i < 2u; i++) {
    if (!UartReadByte (Uart, &Byte, 250u, StopReq)) {
      *OutLen = Total;
      return FALSE;
    }
    if (Total < BufCap) {
      Buf[Total] = Byte;
    }
    Total++;
  }

  ParamLen = Buf[2];
  for (i = 0; i < ParamLen; i++) {
    if (!UartReadByte (Uart, &Byte, 250u, StopReq)) {
      *OutLen = Total;
      return FALSE;
    }
    if (Total < BufCap) {
      Buf[Total] = Byte;
    }
    Total++;
  }

  *OutLen = (Total <= BufCap) ? Total : BufCap;
  return TRUE;
}

static BOOLEAN
HciSendRawCmdExpectComplete (
  PBT_CONTEXT Ctx,
  USHORT Opcode,
  UCHAR ParamLen,
  const UCHAR *Params,
  UCHAR *EvtBuf,
  ULONG EvtCap,
  ULONG *EvtLen,
  ULONG TimeoutMs,
  BOOLEAN Quiet
  )
{
  UCHAR Frame[260];
  char Hex[96];
  ULONG Attempt;

  if (ParamLen > 255u || (Params == NULL && ParamLen > 0u)) {
    return FALSE;
  }
  Frame[0] = HCI_PKT_CMD;
  Frame[1] = (UCHAR)(Opcode & 0xFFu);
  Frame[2] = (UCHAR)((Opcode >> 8) & 0xFFu);
  Frame[3] = ParamLen;
  if (ParamLen > 0u) {
    RtlCopyMemory (&Frame[4], Params, ParamLen);
  }

  if (!UartWriteBytes (Ctx->Uart, Frame, (ULONG)ParamLen + 4u, 250u)) {
    TRACE_BT ("TX timeout op=0x%04x plen=%u UTRSTAT=%08lx UFSTAT=%08lx UMSTAT=%08lx",
              Opcode, ParamLen,
              Read32 (Ctx->Uart, UART_UTRSTAT),
              Read32 (Ctx->Uart, UART_UFSTAT),
              Read32 (Ctx->Uart, UART_UMSTAT));
    RtlZeroMemory (Frame, sizeof (Frame));
    return FALSE;
  }
  RtlZeroMemory (Frame, sizeof (Frame));

  for (Attempt = 0; Attempt < 4u; Attempt++) {
    USHORT RspOp;
    if (!HciReadEvent (Ctx->Uart, EvtBuf, EvtCap, EvtLen, TimeoutMs, &Ctx->StopRequested)) {
      if (!Quiet) {
        FormatHex (EvtBuf, *EvtLen, 12u, Hex, sizeof (Hex));
        TRACE_BT ("RX timeout op=0x%04x got=%lu [%s] UFSTAT=%08lx UMSTAT=%08lx",
                  Opcode, *EvtLen, Hex,
                  Read32 (Ctx->Uart, UART_UFSTAT),
                  Read32 (Ctx->Uart, UART_UMSTAT));
      }
      return FALSE;
    }
    if (*EvtLen >= 7u && EvtBuf[0] == HCI_PKT_EVT && EvtBuf[1] == HCI_EVT_CMD_COMP) {
      RspOp = (USHORT)EvtBuf[4] | ((USHORT)EvtBuf[5] << 8);
      if (RspOp == Opcode) {
        return TRUE;
      }
      if (!Quiet) {
        TRACE_BT ("other CC op=0x%04x", RspOp);
      }
    } else if (!Quiet) {
      TRACE_BT ("other evt=0x%02x len=%lu", (*EvtLen >= 2u) ? EvtBuf[1] : 0u, *EvtLen);
    }
  }
  return FALSE;
}

static NTSTATUS
ReadFileBlob (PCWSTR NtPath, PUCHAR *OutBuf, ULONG *OutLen)
{
  UNICODE_STRING PathStr;
  OBJECT_ATTRIBUTES Oa;
  IO_STATUS_BLOCK Iosb;
  HANDLE File = NULL;
  FILE_STANDARD_INFORMATION StdInfo;
  ULONG Size;
  ULONG Offset = 0;
  PUCHAR Buf = NULL;
  NTSTATUS Status;

  *OutBuf = NULL;
  *OutLen = 0u;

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

  if (StdInfo.EndOfFile.QuadPart <= 0 || StdInfo.EndOfFile.QuadPart > HCD_MAX_BYTES) {
    ZwClose (File);
    return STATUS_FILE_TOO_LARGE;
  }
  Size = (ULONG)StdInfo.EndOfFile.QuadPart;

  Buf = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, Size, 'DCBH');
  if (Buf == NULL) {
    ZwClose (File);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  while (Offset < Size) {
    ULONG Chunk = Size - Offset;
    Status = ZwReadFile (File, NULL, NULL, NULL, &Iosb, Buf + Offset, Chunk, NULL, NULL);
    if (!NT_SUCCESS (Status)) {
      ExFreePoolWithTag (Buf, 'DCBH');
      ZwClose (File);
      return Status;
    }
    if (Iosb.Information == 0u) {
      break;
    }
    Offset += (ULONG)Iosb.Information;
  }
  ZwClose (File);

  if (Offset != Size) {
    RtlZeroMemory (Buf, Size);
    ExFreePoolWithTag (Buf, 'DCBH');
    return STATUS_END_OF_FILE;
  }

  *OutBuf = Buf;
  *OutLen = Size;
  return STATUS_SUCCESS;
}

static BOOLEAN
QueryControllerIdentity (PBT_CONTEXT Ctx, USHORT *OutLmpSub, USHORT *OutManuf, BOOLEAN LogName)
{
  UCHAR Evt[264];
  ULONG EvtLen = 0;

  *OutLmpSub = 0;
  *OutManuf  = 0;

  if (!HciSendRawCmdExpectComplete (Ctx, HCI_OP_READ_VER, 0, NULL,
                                    Evt, sizeof (Evt), &EvtLen, 500u, FALSE) ||
      EvtLen < 15u || Evt[6] != 0x00u) {
    return FALSE;
  }

  *OutManuf  = (USHORT)Evt[11] | ((USHORT)Evt[12] << 8);
  *OutLmpSub = (USHORT)Evt[13] | ((USHORT)Evt[14] << 8);
  TRACE_BT ("version hci=%u(0x%04x) lmp=%u(0x%04x) manuf=0x%04x",
            Evt[7], (USHORT)Evt[8] | ((USHORT)Evt[9] << 8),
            Evt[10], *OutLmpSub, *OutManuf);

  EvtLen = 0;
  if (HciSendRawCmdExpectComplete (Ctx, HCI_OP_READ_BDADDR, 0, NULL,
                                   Evt, sizeof (Evt), &EvtLen, 500u, FALSE) &&
      EvtLen >= 13u && Evt[6] == 0x00u) {
    TRACE_BT ("bd_addr %02x:%02x:%02x:%02x:%02x:%02x",
              Evt[12], Evt[11], Evt[10], Evt[9], Evt[8], Evt[7]);
  }

  if (LogName) {
    EvtLen = 0;
    if (HciSendRawCmdExpectComplete (Ctx, HCI_OP_READ_NAME, 0, NULL,
                                     Evt, sizeof (Evt), &EvtLen, 500u, FALSE) &&
        EvtLen >= 8u && Evt[6] == 0x00u) {
      char Name[64];
      ULONG Copy = EvtLen - 7u;
      ULONG k;
      if (Copy >= sizeof (Name)) {
        Copy = sizeof (Name) - 1u;
      }
      for (k = 0; k < Copy; k++) {
        UCHAR c = Evt[7u + k];
        if (c == '\0') {
          break;
        }
        Name[k] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : '?';
      }
      Name[k] = '\0';
      TRACE_BT ("local_name=\"%s\"", Name);
    }
  }
  return TRUE;
}

static BOOLEAN
RunHciResetRetry (PBT_CONTEXT Ctx, ULONG MaxTries, const char *Tag)
{
  UCHAR Evt[64];
  char Hex[48];
  ULONG Try, EvtLen = 0;

  for (Try = 0; Try < MaxTries && Ctx->StopRequested == 0; Try++) {
    EvtLen = 0;
    if (HciSendRawCmdExpectComplete (Ctx, HCI_OP_RESET, 0, NULL,
                                     Evt, sizeof (Evt), &EvtLen, 500u, FALSE) &&
        EvtLen >= 7u && Evt[6] == 0x00u) {
      FormatHex (Evt, EvtLen, 12u, Hex, sizeof (Hex));
      TRACE_BT ("%s HCI_Reset RX[%lu]: %s", Tag, EvtLen, Hex);
      return TRUE;
    }
    SleepMs (100);
  }
  return FALSE;
}

static BOOLEAN
DownloadPatchramHcd (PBT_CONTEXT Ctx, const UCHAR *Hcd, ULONG HcdLen, ULONG *OutRecords)
{
  UCHAR Evt[64];
  ULONG EvtLen = 0;
  ULONG Pos = 0;
  ULONG Records = 0;
  USHORT LastOp = 0;
  static const UCHAR LaunchDefault[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };

  *OutRecords = 0u;

  // Step 1: Enter Broadcom minidriver / download mode (0xFC2E).
  if (!HciSendRawCmdExpectComplete (Ctx, HCI_VSC_DOWNLOAD_MINIDRV, 0, NULL,
                                    Evt, sizeof (Evt), &EvtLen, 1000u, FALSE) ||
      EvtLen < 7u || Evt[6] != 0x00u) {
    TRACE_BT ("Download_Minidriver (0xFC2E) failed st=0x%02x",
              (EvtLen >= 7u) ? Evt[6] : 0xFFu);
    return FALSE;
  }
  SleepMs (50);

  // Step 2: Stream HCD records verbatim without ever logging payload bytes.
  while (Pos < HcdLen) {
    USHORT Op;
    UCHAR Plen;

    if ((HcdLen - Pos) < 3u) {
      TRACE_BT ("HCD truncated header at pos=%lu/%lu", Pos, HcdLen);
      return FALSE;
    }
    Op   = (USHORT)Hcd[Pos] | ((USHORT)Hcd[Pos + 1u] << 8);
    Plen = Hcd[Pos + 2u];
    Pos += 3u;
    if ((HcdLen - Pos) < (ULONG)Plen) {
      TRACE_BT ("HCD truncated payload at rec=%lu op=0x%04x need=%u", Records, Op, Plen);
      return FALSE;
    }

    if (Ctx->StopRequested != 0) {
      return FALSE;
    }

    EvtLen = 0;
    if (!HciSendRawCmdExpectComplete (Ctx, Op, Plen, (Plen > 0u) ? (Hcd + Pos) : NULL,
                                      Evt, sizeof (Evt), &EvtLen, 1000u, TRUE) ||
        EvtLen < 7u || Evt[6] != 0x00u) {
      TRACE_BT ("HCD rec #%lu op=0x%04x len=%u failed st=0x%02x",
                Records, Op, Plen, (EvtLen >= 7u) ? Evt[6] : 0xFFu);
      return FALSE;
    }

    Pos += (ULONG)Plen;
    LastOp = Op;
    Records++;
  }

  // Step 3: Launch RAM if not already last record in HCD.
  if (LastOp != HCI_VSC_LAUNCH_RAM) {
    EvtLen = 0;
    if (!HciSendRawCmdExpectComplete (Ctx, HCI_VSC_LAUNCH_RAM, sizeof (LaunchDefault),
                                      LaunchDefault, Evt, sizeof (Evt), &EvtLen, 1000u, FALSE) ||
        EvtLen < 7u || Evt[6] != 0x00u) {
      TRACE_BT ("Launch_RAM (0xFC4E) failed st=0x%02x", (EvtLen >= 7u) ? Evt[6] : 0xFFu);
      return FALSE;
    }
  }

  TRACE_BT ("hcd streamed records=%lu bytes=%lu last_op=0x%04x", Records, HcdLen, LastOp);
  *OutRecords = Records;
  SleepMs (250);
  (VOID)UartDrainGarbage (Ctx->Uart, NULL, 0u);
  return TRUE;
}

static BOOLEAN
SwitchControllerAndUartBaud (PBT_CONTEXT Ctx, ULONG TargetBaud)
{
  UART_CLK_PLAN Plan;
  UCHAR Params[6];
  UCHAR Evt[64];
  ULONG EvtLen = 0;

  if (!SelectFastUartClock (Ctx->Cmu, TargetBaud, &Plan)) {
    TRACE_BT ("no PLL clock plan for baud=%lu (TOP6=%08lx)",
              TargetBaud, Read32 (Ctx->Cmu, CLKSRC_TOP6));
    return FALSE;
  }

  TRACE_BT ("baud plan sel=%lu ratio=%lu sclk=%lu ubrdiv=%lu ufrac=%lu actual=%lu",
            Plan.Sel, Plan.Ratio, Plan.SclkHz, Plan.UbrDiv, Plan.UfracVal, Plan.ActualBaud);

  Params[0] = 0x00u;
  Params[1] = 0x00u;
  Params[2] = (UCHAR)(TargetBaud & 0xFFu);
  Params[3] = (UCHAR)((TargetBaud >> 8) & 0xFFu);
  Params[4] = (UCHAR)((TargetBaud >> 16) & 0xFFu);
  Params[5] = (UCHAR)((TargetBaud >> 24) & 0xFFu);

  if (!HciSendRawCmdExpectComplete (Ctx, HCI_VSC_UPDATE_BAUD, sizeof (Params), Params,
                                    Evt, sizeof (Evt), &EvtLen, 1000u, FALSE) ||
      EvtLen < 7u || Evt[6] != 0x00u) {
    TRACE_BT ("Update_UART_Baud_Rate (0xFC18) failed st=0x%02x",
              (EvtLen >= 7u) ? Evt[6] : 0xFFu);
    return FALSE;
  }

  SleepMs (5);
  SetUartMuxAndDiv (Ctx->Cmu, Plan.Sel, Plan.Ratio);
  UartConfigure (Ctx->Uart, Plan.SclkHz, TargetBaud, TRUE);
  SleepMs (15);
  (VOID)UartDrainGarbage (Ctx->Uart, NULL, 0u);

  if (!RunHciResetRetry (Ctx, 3u, "3Mbps")) {
    TRACE_BT ("verify failed at %lu bps, UMSTAT=%02lx UFSTAT=%08lx",
              TargetBaud, Read32 (Ctx->Uart, UART_UMSTAT), Read32 (Ctx->Uart, UART_UFSTAT));
    return FALSE;
  }

  Ctx->ActiveBaud = TargetBaud;
  return TRUE;
}

static VOID
BtPowerOffMasked (PBT_CONTEXT Ctx)
{
  if (Ctx->GpioLb != NULL) {
    Field32 (Ctx->GpioLb, BANK_DAT (GPG0_BASE), GPG0_BT_EN_DAT_BIT, 0u);
  }
  if (Ctx->GpioRt != NULL) {
    Field32 (Ctx->GpioRt, BANK_DAT (GPX3_BASE), GPX3_BWK_DAT_BIT, 0u);
  }
}

VOID
BtProbeWorkItem (WDFWORKITEM WorkItem)
{
  PBT_CONTEXT Ctx = GetBtContext (WdfWorkItemGetParentObject (WorkItem));
  ULONG PreGate, PreSrc, PreMask, PreDiv;
  ULONG PreGpg0Con, PreGpg0Dat, PreGpg0Pud;
  ULONG PreGpa0Con, PreGpa0Pud;
  ULONG PreGpx2Con, PreGpx2Pud, PreGpx3Con, PreGpx3Dat, PreGpx3Pud;
  PUCHAR Hcd = NULL;
  ULONG HcdLen = 0;
  ULONG Records = 0;
  USHORT PreSub = 0, PostSub = 0, Manuf = 0;
  NTSTATUS BlobSt;
  BOOLEAN PassB1 = FALSE, PassB2 = FALSE;

  if (Ctx->StopRequested != 0 ||
      !Ctx->Uart || !Ctx->Cmu || !Ctx->GpioLb || !Ctx->GpioB || !Ctx->GpioRt) {
    return;
  }

  Ctx->KeepPowerOn = ReadParamDword (Ctx->Device, L"KeepPowerOn", 0u);
  Ctx->EnableBthx  = ReadParamDword (Ctx->Device, L"EnableBthx", 1u);
  Ctx->TargetBaud  = ReadParamDword (Ctx->Device, L"TargetBaud", 3000000u);
  if (Ctx->TargetBaud == 0u) {
    Ctx->TargetBaud = 3000000u;
  }
  TRACE_BT ("cfg KeepPowerOn=%lu EnableBthx=%lu TargetBaud=%lu",
            Ctx->KeepPowerOn, Ctx->EnableBthx, Ctx->TargetBaud);

  PreGate = Read32 (Ctx->Cmu, CLKGATE_IP_PERIC);
  PreSrc  = Read32 (Ctx->Cmu, CLKSRC_PERIC0);
  PreMask = Read32 (Ctx->Cmu, CLKSRC_MASK_PERIC0);
  PreDiv  = Read32 (Ctx->Cmu, CLKDIV_PERIC0);

  PreGpg0Con = Read32 (Ctx->GpioLb, BANK_CON (GPG0_BASE));
  PreGpg0Dat = Read32 (Ctx->GpioLb, BANK_DAT (GPG0_BASE));
  PreGpg0Pud = Read32 (Ctx->GpioLb, BANK_PUD (GPG0_BASE));
  PreGpa0Con = Read32 (Ctx->GpioB, BANK_CON (GPA0_BASE));
  PreGpa0Pud = Read32 (Ctx->GpioB, BANK_PUD (GPA0_BASE));
  PreGpx2Con = Read32 (Ctx->GpioRt, BANK_CON (GPX2_BASE));
  PreGpx2Pud = Read32 (Ctx->GpioRt, BANK_PUD (GPX2_BASE));
  PreGpx3Con = Read32 (Ctx->GpioRt, BANK_CON (GPX3_BASE));
  PreGpx3Dat = Read32 (Ctx->GpioRt, BANK_DAT (GPX3_BASE));
  PreGpx3Pud = Read32 (Ctx->GpioRt, BANK_PUD (GPX3_BASE));

  // Configure CMU UART0 clocks: clk_xtal (24 MHz), ratio 0 (div 1), unmask + gate ON.
  SetUartMuxAndDiv (Ctx->Cmu, 0u, 0u);

  // Configure strictly masked GPIOs (never disturb GPG0(0..6) or GPA0(4..7)).
  Field32 (Ctx->GpioB, BANK_PUD (GPA0_BASE), GPA0_UART_PUD_MASK, 0u);
  Field32 (Ctx->GpioB, BANK_CON (GPA0_BASE), GPA0_UART_CON_MASK, GPA0_UART_CON_SFN2);

  Field32 (Ctx->GpioRt, BANK_PUD (GPX2_BASE), GPX2_HWK_PUD_MASK, 0u);
  Field32 (Ctx->GpioRt, BANK_CON (GPX2_BASE), GPX2_HWK_CON_MASK, 0u);

  Field32 (Ctx->GpioRt, BANK_PUD (GPX3_BASE), GPX3_BWK_PUD_MASK, 0u);
  Field32 (Ctx->GpioRt, BANK_DAT (GPX3_BASE), GPX3_BWK_DAT_BIT, GPX3_BWK_DAT_BIT);
  Field32 (Ctx->GpioRt, BANK_CON (GPX3_BASE), GPX3_BWK_CON_MASK, GPX3_BWK_CON_OUT);

  Field32 (Ctx->GpioLb, BANK_PUD (GPG0_BASE), GPG0_BT_EN_PUD_MASK, 0u);
  Field32 (Ctx->GpioLb, BANK_DAT (GPG0_BASE), GPG0_BT_EN_DAT_BIT, 0u);
  Field32 (Ctx->GpioLb, BANK_CON (GPG0_BASE), GPG0_BT_EN_CON_MASK, GPG0_BT_EN_CON_OUT);

  // Clean reset pulse and configure UART0 at 115200 bps AFC=1.
  SleepMs (25);
  UartConfigure (Ctx->Uart, XXTI_HZ, 115200u, TRUE);
  Ctx->ActiveBaud = 115200u;

  Field32 (Ctx->GpioLb, BANK_DAT (GPG0_BASE), GPG0_BT_EN_DAT_BIT, GPG0_BT_EN_DAT_BIT);
  SleepMs (150);
  (VOID)UartDrainGarbage (Ctx->Uart, NULL, 0u);

  if (RunHciResetRetry (Ctx, 3u, "B1") &&
      QueryControllerIdentity (Ctx, &PreSub, &Manuf, TRUE)) {
    Ctx->PreLmpSubver = PreSub;
    PassB1 = TRUE;
    TRACE_BT ("B1 PASS manuf=0x%04x pre_lmp_subver=0x%04x", Manuf, PreSub);
  } else {
    TRACE_BT ("B1 FAIL UMSTAT=%02lx UFSTAT=%08lx",
              Read32 (Ctx->Uart, UART_UMSTAT), Read32 (Ctx->Uart, UART_UFSTAT));
    goto Done;
  }

  // Jalon B2: load bcm4350.hcd from disk (never logged).
  BlobSt = ReadFileBlob (HCD_NT_PATH, &Hcd, &HcdLen);
  if (!NT_SUCCESS (BlobSt)) {
    TRACE_BT ("hcd read skipped st=%08lx (staying B1)", (ULONG)BlobSt);
    goto Done;
  }
  TRACE_BT ("hcd loaded size=%lu B", HcdLen);

  if (DownloadPatchramHcd (Ctx, Hcd, HcdLen, &Records)) {
    if (RunHciResetRetry (Ctx, 5u, "post-patch") &&
        QueryControllerIdentity (Ctx, &PostSub, &Manuf, TRUE)) {
      Ctx->PatchApplied  = TRUE;
      Ctx->PostLmpSubver = PostSub;

      if (Ctx->TargetBaud > 115200u) {
        if (!SwitchControllerAndUartBaud (Ctx, Ctx->TargetBaud)) {
          // Restore 115200 on UART0 if fast switch fails.
          TRACE_BT ("%s", "baud switch failed, staying at 115200? re-resetting");
          SetUartMuxAndDiv (Ctx->Cmu, 0u, 0u);
          UartConfigure (Ctx->Uart, XXTI_HZ, 115200u, TRUE);
          Ctx->ActiveBaud = 115200u;
          goto Done;
        }
        (VOID)QueryControllerIdentity (Ctx, &PostSub, &Manuf, FALSE);
        Ctx->PostLmpSubver = PostSub;
      }

      PassB2 = TRUE;
      TRACE_BT ("B2 PASS lmp_subver=0x%04x->0x%04x baud=%lu records=%lu bytes=%lu",
                PreSub, PostSub, Ctx->ActiveBaud, Records, HcdLen);
    }
  }

Done:
  if (Hcd != NULL) {
    RtlZeroMemory (Hcd, HcdLen);
    ExFreePoolWithTag (Hcd, 'DCBH');
    Hcd = NULL;
  }

  if (PassB2 && Ctx->EnableBthx != 0u && Ctx->StopRequested == 0) {
    NTSTATUS BthxSt = BthxStartAndCreatePdo (Ctx);
    if (NT_SUCCESS (BthxSt)) {
      TRACE_BT ("B3 transport active baud=%lu (BT_EN=1)", Ctx->ActiveBaud);
      return;
    }
    TRACE_BT ("B3 init failed st=%08lx", (ULONG)BthxSt);
  }

  if ((PassB1 || PassB2) && Ctx->KeepPowerOn != 0u) {
    TRACE_BT ("KeepPowerOn=1 leaving BT_EN=1 baud=%lu", Ctx->ActiveBaud);
    return;
  }

  BtPowerOffMasked (Ctx);
  Field32 (Ctx->GpioLb, BANK_CON (GPG0_BASE), GPG0_BT_EN_CON_MASK, PreGpg0Con);
  Field32 (Ctx->GpioLb, BANK_DAT (GPG0_BASE), GPG0_BT_EN_DAT_BIT, PreGpg0Dat);
  Field32 (Ctx->GpioLb, BANK_PUD (GPG0_BASE), GPG0_BT_EN_PUD_MASK, PreGpg0Pud);

  Field32 (Ctx->GpioRt, BANK_CON (GPX3_BASE), GPX3_BWK_CON_MASK, PreGpx3Con);
  Field32 (Ctx->GpioRt, BANK_DAT (GPX3_BASE), GPX3_BWK_DAT_BIT, PreGpx3Dat);
  Field32 (Ctx->GpioRt, BANK_PUD (GPX3_BASE), GPX3_BWK_PUD_MASK, PreGpx3Pud);

  Field32 (Ctx->GpioRt, BANK_CON (GPX2_BASE), GPX2_HWK_CON_MASK, PreGpx2Con);
  Field32 (Ctx->GpioRt, BANK_PUD (GPX2_BASE), GPX2_HWK_PUD_MASK, PreGpx2Pud);

  Field32 (Ctx->GpioB, BANK_CON (GPA0_BASE), GPA0_UART_CON_MASK, PreGpa0Con);
  Field32 (Ctx->GpioB, BANK_PUD (GPA0_BASE), GPA0_UART_PUD_MASK, PreGpa0Pud);

  Field32 (Ctx->Cmu, CLKSRC_MASK_PERIC0, UART0_MASK_BIT, PreMask);
  Field32 (Ctx->Cmu, CLKDIV_PERIC0, UART0_DIV_MASK, PreDiv);
  Field32 (Ctx->Cmu, CLKSRC_PERIC0, UART0_SRC_MASK, PreSrc);
  Field32 (Ctx->Cmu, CLKGATE_IP_PERIC, UART0_GATE_BIT, PreGate);
  TRACE_BT ("BT_EN=0 restored (KeepPowerOn=%lu)", Ctx->KeepPowerOn);
}

NTSTATUS
BtPrepareHardware (
  WDFDEVICE Device,
  WDFCMRESLIST ResourcesRaw,
  WDFCMRESLIST ResourcesTranslated
  )
{
  PBT_CONTEXT Ctx = GetBtContext (Device);
  ULONG Count = WdfCmResourceListGetCount (ResourcesTranslated);
  ULONG i;
  PHYSICAL_ADDRESS UartPa;

  UNREFERENCED_PARAMETER (ResourcesRaw);

  UartPa.QuadPart = UART0_PA;
  for (i = 0; i < Count; i++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc =
        WdfCmResourceListGetDescriptor (ResourcesTranslated, i);
    if (Desc->Type == CmResourceTypeMemory) {
      UartPa = Desc->u.Memory.Start;
      break;
    }
  }
  Ctx->UartPa = UartPa;
  Ctx->Uart   = (PUCHAR)MmMapIoSpace (UartPa, PAGE_SIZE, MmNonCached);
  Ctx->Cmu    = MapPage (PERIC_PA);
  Ctx->GpioLb = MapPage (GPIO_LB_PA);
  Ctx->GpioB  = MapPage (GPIO_B_PA);
  Ctx->GpioRt = MapPage (GPIO_RT_PA);

  TRACE_BT ("PrepareHardware UartPa=%08lx ok=%u",
            UartPa.LowPart,
            (Ctx->Uart && Ctx->Cmu && Ctx->GpioLb && Ctx->GpioB && Ctx->GpioRt) ? 1u : 0u);

  if (!Ctx->Uart || !Ctx->Cmu || !Ctx->GpioLb || !Ctx->GpioB || !Ctx->GpioRt) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  return STATUS_SUCCESS;
}

NTSTATUS
BtReleaseHardware (WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
  PBT_CONTEXT Ctx = GetBtContext (Device);

  UNREFERENCED_PARAMETER (ResourcesTranslated);

  BthxStopTransport (Ctx);

  if (Ctx->Uart)   { MmUnmapIoSpace (Ctx->Uart, PAGE_SIZE);   Ctx->Uart = NULL; }
  if (Ctx->Cmu)    { MmUnmapIoSpace (Ctx->Cmu, PAGE_SIZE);    Ctx->Cmu = NULL; }
  if (Ctx->GpioLb) { MmUnmapIoSpace (Ctx->GpioLb, PAGE_SIZE); Ctx->GpioLb = NULL; }
  if (Ctx->GpioB)  { MmUnmapIoSpace (Ctx->GpioB, PAGE_SIZE);  Ctx->GpioB = NULL; }
  if (Ctx->GpioRt) { MmUnmapIoSpace (Ctx->GpioRt, PAGE_SIZE); Ctx->GpioRt = NULL; }
  return STATUS_SUCCESS;
}

NTSTATUS
BtD0Entry (WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
  PBT_CONTEXT Ctx = GetBtContext (Device);

  UNREFERENCED_PARAMETER (PreviousState);
  InterlockedExchange (&Ctx->StopRequested, 0);
  if (!Ctx->Probed) {
    Ctx->Probed = TRUE;
    WdfWorkItemEnqueue (Ctx->ProbeWork);
  }
  return STATUS_SUCCESS;
}

NTSTATUS
BtD0Exit (WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
  PBT_CONTEXT Ctx = GetBtContext (Device);

  UNREFERENCED_PARAMETER (TargetState);
  InterlockedExchange (&Ctx->StopRequested, 1);
  if (Ctx->ProbeWork != NULL) {
    WdfWorkItemFlush (Ctx->ProbeWork);
  }
  BthxStopTransport (Ctx);
  BtPowerOffMasked (Ctx);
  return STATUS_SUCCESS;
}

NTSTATUS
BtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS PnpPower;
  WDF_OBJECT_ATTRIBUTES Attr;
  WDF_WORKITEM_CONFIG WorkCfg;
  WDF_INTERRUPT_CONFIG IntCfg;
  WDFDEVICE Device;
  PBT_CONTEXT Ctx;
  NTSTATUS Status;

  UNREFERENCED_PARAMETER (Driver);

  WdfDeviceInitSetDeviceType (Init, FILE_DEVICE_BUS_EXTENDER);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&PnpPower);
  PnpPower.EvtDevicePrepareHardware = BtPrepareHardware;
  PnpPower.EvtDeviceReleaseHardware = BtReleaseHardware;
  PnpPower.EvtDeviceD0Entry         = BtD0Entry;
  PnpPower.EvtDeviceD0Exit          = BtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &PnpPower);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attr, BT_CONTEXT);
  Attr.ExecutionLevel = WdfExecutionLevelPassive;
  Status = WdfDeviceCreate (&Init, &Attr, &Device);
  if (!NT_SUCCESS (Status)) {
    TRACE_BT ("WdfDeviceCreate=%08lx", (ULONG)Status);
    return Status;
  }

  Ctx = GetBtContext (Device);
  Ctx->Device = Device;
  BthxInitTransportState (Ctx);

  WDF_WORKITEM_CONFIG_INIT (&WorkCfg, BtProbeWorkItem);
  WDF_OBJECT_ATTRIBUTES_INIT (&Attr);
  Attr.ParentObject = Device;
  Status = WdfWorkItemCreate (&WorkCfg, &Attr, &Ctx->ProbeWork);
  if (!NT_SUCCESS (Status)) {
    TRACE_BT ("WdfWorkItemCreate=%08lx", (ULONG)Status);
    return Status;
  }

  // Bind UART0 interrupt (DSDT Interrupt 83); kept masked until B3 transport starts.
  WDF_INTERRUPT_CONFIG_INIT (&IntCfg, BthxInterruptIsr, BthxInterruptDpc);
  IntCfg.EvtInterruptDisable = BthxInterruptDisable;
  IntCfg.PassiveHandling     = FALSE;
  Status = WdfInterruptCreate (Device, &IntCfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Interrupt);
  TRACE_BT ("DeviceAdd=%08lx int=%08lx", (ULONG)Status, (ULONG)Ctx->Interrupt);
  if (!NT_SUCCESS (Status)) {
    // Non-fatal in B1/B2 mode (e.g. ROOT\EXYN5011 without IRQ resource).
    Ctx->Interrupt = NULL;
  }
  return STATUS_SUCCESS;
}

VOID
BtDriverUnload (WDFDRIVER Driver)
{
  UNREFERENCED_PARAMETER (Driver);
  if (mOsLog != NULL) {
    MmUnmapIoSpace ((PVOID)mOsLog, OS_LOG_SIZE);
    mOsLog = NULL;
  }
}

NTSTATUS
DriverEntry (PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
  WDF_DRIVER_CONFIG Config;
  NTSTATUS Status;

  OsLogInit ();
  WDF_DRIVER_CONFIG_INIT (&Config, BtDeviceAdd);
  Config.EvtDriverUnload = BtDriverUnload;
  Status = WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                            &Config, WDF_NO_HANDLE);
  TRACE_BT ("DriverEntry=%08lx (G5-B2/B3)", (ULONG)Status);
  if (!NT_SUCCESS (Status) && mOsLog != NULL) {
    MmUnmapIoSpace ((PVOID)mOsLog, OS_LOG_SIZE);
    mOsLog = NULL;
  }
  return Status;
}
