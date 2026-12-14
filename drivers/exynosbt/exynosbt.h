/** @file
  Shared definitions for Exynos 5420 Bluetooth BCM4354 (SM-T700):
  B1 (UART0 probe), B2 (patchram .hcd + 3 Mbps), B3 (BTHX / bthmini.sys).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef EXYNOSBT_H_
#define EXYNOSBT_H_

#include <ntddk.h>
#include <wdf.h>
#include <bthxddi.h>
#include "oslog.h"

#define TRACE_BT(F, ...) do { \
  OsLog ("exynosbt: " F, __VA_ARGS__); \
  DbgPrint ("exynosbt: " F "\n", __VA_ARGS__); \
} while (0)

//
// Physical bases (SM-T700 Exynos 5420).
//
#define UART0_PA            0x12C00000u
#define PERIC_PA            0x10020000u
#define GPIO_LB_PA          0x14000000u   // GPG0
#define GPIO_B_PA           0x14010000u   // GPA0
#define GPIO_RT_PA          0x13400000u   // GPX2, GPX3

#define XXTI_HZ             24000000u
#define HCD_NT_PATH         L"\\SystemRoot\\System32\\drivers\\bcm4350.hcd"
#define HCD_MAX_BYTES       (256u * 1024u)

//
// CMU TOP + PERIC offsets (EXYNOS5_PA_CMU 0x10010000 + 0x10xxx = PERIC_PA + 0x0xxx).
//
#define CLK_CPLL_CON0       0x120u
#define CLK_DPLL_CON0       0x128u
#define CLK_SPLL_CON0       0x160u
#define CLK_MPLL_CON0       0x180u
#define CLKSRC_TOP6         0x218u    // mout_cpll=28, mout_dpll=24, mout_spll=8, mout_mpll=0

#define CLKSRC_PERIC0       0x250u    // UART0_SEL   [6:4] (0=xtal,1=cpll,2=dpll,3=mpll,4=spll)
#define CLKSRC_MASK_PERIC0  0x350u    // UART0_MASK  bit 4
#define CLKDIV_PERIC0       0x558u    // UART0_RATIO [11:8] (div = ratio + 1)
#define CLKGATE_IP_PERIC    0x950u    // CLK_UART0   bit 0

#define UART0_SRC_SHIFT     4u
#define UART0_SRC_MASK      (0x7u << UART0_SRC_SHIFT)
#define UART0_MASK_BIT      (1u << 4)
#define UART0_DIV_SHIFT     8u
#define UART0_DIV_MASK      (0xFu << UART0_DIV_SHIFT)
#define UART0_GATE_BIT      (1u << 0)

//
// GPIO bank offsets and strict bit masks.
//
#define BANK_CON(b)         ((b) + 0x00u)
#define BANK_DAT(b)         ((b) + 0x04u)
#define BANK_PUD(b)         ((b) + 0x08u)

#define GPA0_BASE           0x000u    // GPIO_B_PA: 0=RXD, 1=TXD, 2=CTS, 3=RTS
#define GPA0_UART_CON_MASK  0x0000FFFFu
#define GPA0_UART_CON_SFN2  0x00002222u
#define GPA0_UART_PUD_MASK  0x000000FFu

#define GPG0_BASE           0x080u    // GPIO_LB_PA: 7=BT_EN (preserve pins 0..6!)
#define GPG0_BT_EN_CON_MASK (0xFu << 28)
#define GPG0_BT_EN_CON_OUT  (0x1u << 28)
#define GPG0_BT_EN_DAT_BIT  (1u << 7)
#define GPG0_BT_EN_PUD_MASK (0x3u << 14)

#define GPX2_BASE           0xC40u    // GPIO_RT_PA: 1=BT_HOST_WAKE (input)
#define GPX2_HWK_CON_MASK   (0xFu << 4)
#define GPX2_HWK_DAT_BIT    (1u << 1)
#define GPX2_HWK_PUD_MASK   (0x3u << 2)

#define GPX3_BASE           0xC60u    // GPIO_RT_PA: 2=BT_WAKE (output)
#define GPX3_BWK_CON_MASK   (0xFu << 8)
#define GPX3_BWK_CON_OUT    (0x1u << 8)
#define GPX3_BWK_DAT_BIT    (1u << 2)
#define GPX3_BWK_PUD_MASK   (0x3u << 4)

//
// S5PV210 / Exynos 5420 UART registers.
//
#define UART_ULCON          0x00u
#define UART_UCON           0x04u
#define UART_UFCON          0x08u
#define UART_UMCON          0x0Cu
#define UART_UTRSTAT        0x10u
#define UART_UERSTAT        0x14u
#define UART_UFSTAT         0x18u
#define UART_UMSTAT         0x1Cu
#define UART_UTXH           0x20u
#define UART_URXH           0x24u
#define UART_UBRDIV         0x28u
#define UART_UFRACVAL       0x2Cu
#define UART_UINTP          0x30u
#define UART_UINTSP         0x34u
#define UART_UINTM          0x38u

#define ULCON_8N1           0x03u
#define UCON_POLL_RXTX      0x0085u   // RX=1, TX=1, RX_TIMEOUT_EN=1
#define UCON_IRQ_RXTX       0x03C5u   // + TXILEVEL, RXILEVEL, RXERR_IRQEN
#define UFCON_FIFO_EN       (1u << 0)
#define UFCON_RESET_RX      (1u << 1)
#define UFCON_RESET_TX      (1u << 2)
#define UFCON_RXTRIG8       (2u << 4)
#define UFCON_TXTRIG16      (3u << 8)
#define UFCON_B3_IRQ        (UFCON_FIFO_EN | UFCON_RXTRIG8 | UFCON_TXTRIG16)
#define UMCON_AFC_EN        (1u << 4)
#define UMCON_RTS_LOW       (1u << 0)

#define UTRSTAT_RXDR        (1u << 0)
#define UTRSTAT_TXFE        (1u << 1)
#define UTRSTAT_TXE         (1u << 2)

#define UFSTAT_RX_CNT_MASK  0xFFu
#define UFSTAT_RX_FULL      (1u << 8)
#define UFSTAT_TX_CNT_SHIFT 16
#define UFSTAT_TX_CNT_MASK  (0xFFu << 16)
#define UFSTAT_TX_FULL      (1u << 24)

#define UMSTAT_CTS          (1u << 0)

#define UART_INT_RXD        (1u << 0)
#define UART_INT_ERR        (1u << 1)
#define UART_INT_TXD        (1u << 2)
#define UART_INT_MODEM      (1u << 3)
#define UART_INT_ALL        0x0Fu

//
// H4 HCI packet constants & Broadcom VSC opcodes.
//
#define HCI_PKT_CMD               0x01u
#define HCI_PKT_ACL               0x02u
#define HCI_PKT_SCO               0x03u
#define HCI_PKT_EVT               0x04u
#define HCI_EVT_CMD_COMP          0x0Eu

#define HCI_OP_RESET              0x0C03u
#define HCI_OP_READ_NAME          0x0C14u
#define HCI_OP_READ_VER           0x1001u
#define HCI_OP_READ_BDADDR        0x1009u

#define HCI_VSC_WRITE_BDADDR      0xFC01u
#define HCI_VSC_UPDATE_BAUD       0xFC18u
#define HCI_VSC_DOWNLOAD_MINIDRV  0xFC2Eu
#define HCI_VSC_LAUNCH_RAM        0xFC4Eu

//
// B3 transport ring/queue capacities.
//
#define BT_RAW_RX_SIZE      4096u
#define BT_MAX_ACL_SIZE     1024u
#define BT_MAX_H4_BODY      (BT_MAX_ACL_SIZE + 8u)
#define BT_RX_EVT_SLOTS     16u
#define BT_RX_ACL_SLOTS     16u
#define BT_TX_QUEUE_SLOTS   16u
#define BT_TX_BUF_SIZE      (BT_MAX_ACL_SIZE + 8u)

typedef struct {
  USHORT Len;
  UCHAR  Data[260];
} BT_EVT_SLOT;

typedef struct {
  USHORT Len;
  UCHAR  Data[BT_MAX_ACL_SIZE + 8u];
} BT_ACL_SLOT;

typedef struct {
  WDFREQUEST Request;
  PULONG     OutWritten;
  ULONG      DataLen;
  ULONG      TotalLen;
  ULONG      Sent;
  UCHAR      WireBuf[BT_TX_BUF_SIZE];
} BT_TX_SLOT;

typedef enum {
  H4WaitType = 0,
  H4WaitHdr,
  H4WaitPayload
} H4_PARSE_STATE;

typedef struct {
  WDFDEVICE         Device;
  WDFDEVICE         ChildPdo;
  WDFINTERRUPT      Interrupt;
  WDFWORKITEM       ProbeWork;

  PHYSICAL_ADDRESS  UartPa;
  PUCHAR            Uart;
  PUCHAR            Cmu;
  PUCHAR            GpioLb;
  PUCHAR            GpioB;
  PUCHAR            GpioRt;

  BOOLEAN           Probed;
  BOOLEAN           PatchApplied;
  volatile LONG     StopRequested;
  volatile LONG     BthxActive;

  ULONG             KeepPowerOn;
  ULONG             EnableBthx;
  ULONG             TargetBaud;
  ULONG             ActiveBaud;
  USHORT            PreLmpSubver;
  USHORT            PostLmpSubver;

  // B3 H4 RX pipeline (protected by RxLock; RawRx additionally by Interrupt lock).
  KSPIN_LOCK        RxLock;
  UCHAR             RawRx[BT_RAW_RX_SIZE];
  ULONG             RawHead;
  ULONG             RawTail;
  ULONG             RxOverruns;
  BOOLEAN           TxIrqSignal;

  H4_PARSE_STATE    H4State;
  UCHAR             H4Type;
  ULONG             H4HdrNeed;
  ULONG             H4Expect;
  ULONG             H4Pos;
  UCHAR             H4Buf[BT_MAX_H4_BODY];

  BT_EVT_SLOT       EvtRing[BT_RX_EVT_SLOTS];
  ULONG             EvtHead;
  ULONG             EvtTail;
  ULONG             EvtCount;
  ULONG             EvtDrops;

  BT_ACL_SLOT       AclRing[BT_RX_ACL_SLOTS];
  ULONG             AclHead;
  ULONG             AclTail;
  ULONG             AclCount;
  ULONG             AclDrops;

  // B3 H4 TX pipeline (protected by TxLock).
  KSPIN_LOCK        TxLock;
  BT_TX_SLOT        TxRing[BT_TX_QUEUE_SLOTS];
  ULONG             TxHead;
  ULONG             TxTail;
  ULONG             TxCount;

  // B3 PDO queues & terse diagnostics.
  WDFQUEUE          ReadEvtQueue;
  WDFQUEUE          ReadAclQueue;
  ULONG             StatWrites;
  ULONG             StatReads;
  ULONG             StatIoErr;
  BOOLEAN           BufModeLogged;
} BT_CONTEXT, *PBT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (BT_CONTEXT, GetBtContext)

typedef struct {
  PBT_CONTEXT Parent;
} BT_PDO_CONTEXT, *PBT_PDO_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (BT_PDO_CONTEXT, GetPdoContext)

static __inline ULONG
Read32 (PUCHAR Base, ULONG Offset)
{
  return READ_REGISTER_ULONG ((PULONG)(Base + Offset));
}

static __inline VOID
Write32 (PUCHAR Base, ULONG Offset, ULONG Value)
{
  WRITE_REGISTER_ULONG ((PULONG)(Base + Offset), Value);
}

static __inline UCHAR
Read8 (PUCHAR Base, ULONG Offset)
{
  return READ_REGISTER_UCHAR (Base + Offset);
}

static __inline VOID
Write8 (PUCHAR Base, ULONG Offset, UCHAR Value)
{
  WRITE_REGISTER_UCHAR (Base + Offset, Value);
}

static __inline VOID
Field32 (PUCHAR Base, ULONG Offset, ULONG Mask, ULONG Value)
{
  ULONG Cur = Read32 (Base, Offset);
  Write32 (Base, Offset, (Cur & ~Mask) | (Value & Mask));
}

static __inline ULONG
UartRxCount (PUCHAR Uart)
{
  ULONG Ufstat = Read32 (Uart, UART_UFSTAT);
  if ((Ufstat & UFSTAT_RX_FULL) != 0u) {
    return 256u;
  }
  return Ufstat & UFSTAT_RX_CNT_MASK;
}

// B3 transport entrypoints (exynosbt_bthx.c).
EVT_WDF_INTERRUPT_ISR         BthxInterruptIsr;
EVT_WDF_INTERRUPT_DPC         BthxInterruptDpc;
EVT_WDF_INTERRUPT_DISABLE     BthxInterruptDisable;

VOID
BthxInitTransportState (PBT_CONTEXT Ctx);

NTSTATUS
BthxStartAndCreatePdo (PBT_CONTEXT Ctx);

VOID
BthxStopTransport (PBT_CONTEXT Ctx);

#endif
