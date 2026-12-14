/** @file
  Windows RT 8.1 Bluetooth Extensibility Transport (BTHX DDI) + UART0 IRQ pump.
  Exposes a static child PDO with CompatibleID MS_BTHX_BTHMINI so inbox bthmini.sys
  + bthport.sys attach directly on top of our patched 3 Mbps BCM4354.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#define OSLOG_EXTERN
#include "exynosbt.h"

EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL          BthxIoDeviceControl;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL          BthxIoInternalDeviceControl;
EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE       BthxReadCanceled;

VOID
BthxInitTransportState (PBT_CONTEXT Ctx)
{
  KeInitializeSpinLock (&Ctx->RxLock);
  KeInitializeSpinLock (&Ctx->TxLock);
}

static NTSTATUS
BthxGetBuffers (
  PBT_CONTEXT Ctx,
  WDFREQUEST Request,
  PVOID *InBuf,
  ULONG *InLen,
  PVOID *OutBuf,
  ULONG *OutLen
  )
{
  PIRP Irp = WdfRequestWdmGetIrp (Request);
  PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation (Irp);
  ULONG ILen = Sp->Parameters.DeviceIoControl.InputBufferLength;
  ULONG OLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
  PVOID IB = Sp->Parameters.DeviceIoControl.Type3InputBuffer;
  PVOID OB = Irp->UserBuffer;

  if (Irp->RequestorMode != KernelMode) {
    return STATUS_ACCESS_DENIED;
  }

  // METHOD_NEITHER IOCTLs from bthmini use Type3InputBuffer / UserBuffer;
  // fall back to AssociatedIrp.SystemBuffer if a buffered caller appears.
  if (ILen > 0u && IB == NULL && Irp->AssociatedIrp.SystemBuffer != NULL) {
    IB = Irp->AssociatedIrp.SystemBuffer;
  }
  if (OLen > 0u && OB == NULL && Irp->AssociatedIrp.SystemBuffer != NULL) {
    OB = Irp->AssociatedIrp.SystemBuffer;
  }
  if (!Ctx->BufModeLogged) {
    Ctx->BufModeLogged = TRUE;
    TRACE_BT ("BTHX buf mode: Type3=%p User=%p Sys=%p",
              Sp->Parameters.DeviceIoControl.Type3InputBuffer,
              Irp->UserBuffer,
              Irp->AssociatedIrp.SystemBuffer);
  }

  *InBuf  = IB;
  *InLen  = ILen;
  *OutBuf = OB;
  *OutLen = OLen;
  return STATUS_SUCCESS;
}

static VOID
BthxDeliverCompletedPacket (PBT_CONTEXT Ctx, UCHAR PktType, const UCHAR *Data, ULONG Len)
{
  WDFQUEUE Queue = (PktType == HciPacketEvent) ? Ctx->ReadEvtQueue : Ctx->ReadAclQueue;
  WDFREQUEST Req = NULL;
  NTSTATUS St;
  PVOID InBuf = NULL, OutBuf = NULL;
  ULONG InLen = 0, OutLen = 0;
  KIRQL OldIrql;

  // Try satisfying a waiting READ_HCI request; check once more under RxLock so
  // BthxHandleReadHci cannot miss a wakeup across SMP cores.
  Req = NULL;
  St = WdfIoQueueRetrieveNextRequest (Queue, &Req);
  if (!NT_SUCCESS (St) || Req == NULL) {
    KeAcquireSpinLock (&Ctx->RxLock, &OldIrql);
    St = WdfIoQueueRetrieveNextRequest (Queue, &Req);
    if (!NT_SUCCESS (St) || Req == NULL) {
      if (PktType == HciPacketEvent) {
        if (Ctx->EvtCount < BT_RX_EVT_SLOTS && Len <= sizeof (Ctx->EvtRing[0].Data)) {
          BT_EVT_SLOT *Slot = &Ctx->EvtRing[Ctx->EvtTail];
          Slot->Len = (USHORT)Len;
          RtlCopyMemory (Slot->Data, Data, Len);
          Ctx->EvtTail = (Ctx->EvtTail + 1u) % BT_RX_EVT_SLOTS;
          Ctx->EvtCount++;
        } else {
          Ctx->EvtDrops++;
        }
      } else if (PktType == HciPacketAclData) {
        if (Ctx->AclCount < BT_RX_ACL_SLOTS && Len <= sizeof (Ctx->AclRing[0].Data)) {
          BT_ACL_SLOT *Slot = &Ctx->AclRing[Ctx->AclTail];
          Slot->Len = (USHORT)Len;
          RtlCopyMemory (Slot->Data, Data, Len);
          Ctx->AclTail = (Ctx->AclTail + 1u) % BT_RX_ACL_SLOTS;
          Ctx->AclCount++;
        } else {
          Ctx->AclDrops++;
        }
      }
      KeReleaseSpinLock (&Ctx->RxLock, OldIrql);
      return;
    }
    KeReleaseSpinLock (&Ctx->RxLock, OldIrql);
  }

  St = BthxGetBuffers (Ctx, Req, &InBuf, &InLen, &OutBuf, &OutLen);
  if (!NT_SUCCESS (St) || OutBuf == NULL ||
      OutLen < (FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len)) {
    TRACE_BT ("READ_HCI out too small need=%lu got=%lu",
              FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len, OutLen);
    WdfRequestComplete (Req, STATUS_BUFFER_TOO_SMALL);
    return;
  }
  {
    PBTHX_HCI_READ_WRITE_CONTEXT Rw = (PBTHX_HCI_READ_WRITE_CONTEXT)OutBuf;
    ULONG Total = FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len;
    Rw->DataLen = Len;
    Rw->Type    = PktType;
    RtlCopyMemory (Rw->Data, Data, Len);
    if (Ctx->StatReads < 8u) {
      TRACE_BT ("BTHX READ #%lu type=%u len=%lu id=0x%02x",
                Ctx->StatReads + 1u, PktType, Len, (Len > 0u) ? Data[0] : 0u);
    }
    Ctx->StatReads++;
    WdfRequestCompleteWithInformation (Req, STATUS_SUCCESS, Total);
  }
}

static VOID
BthxFeedH4Byte (PBT_CONTEXT Ctx, UCHAR Byte)
{
  switch (Ctx->H4State) {
  case H4WaitType:
    Ctx->H4Type = Byte;
    Ctx->H4Pos  = 0;
    if (Byte == HCI_PKT_EVT) {
      Ctx->H4HdrNeed = 2u;
      Ctx->H4State   = H4WaitHdr;
    } else if (Byte == HCI_PKT_ACL) {
      Ctx->H4HdrNeed = 4u;
      Ctx->H4State   = H4WaitHdr;
    } else if (Byte == HCI_PKT_SCO) {
      Ctx->H4HdrNeed = 3u;
      Ctx->H4State   = H4WaitHdr;
    }
    break;

  case H4WaitHdr:
    if (Ctx->H4Pos < sizeof (Ctx->H4Buf)) {
      Ctx->H4Buf[Ctx->H4Pos++] = Byte;
    }
    if (Ctx->H4Pos == Ctx->H4HdrNeed) {
      ULONG BodyLen = 0;
      if (Ctx->H4Type == HCI_PKT_EVT) {
        BodyLen = Ctx->H4Buf[1];
      } else if (Ctx->H4Type == HCI_PKT_ACL) {
        BodyLen = (ULONG)Ctx->H4Buf[2] | ((ULONG)Ctx->H4Buf[3] << 8);
      } else {
        BodyLen = Ctx->H4Buf[2];
      }
      Ctx->H4Expect = Ctx->H4HdrNeed + BodyLen;
      if (Ctx->H4Expect > sizeof (Ctx->H4Buf)) {
        // Resync on oversize malformed frame.
        Ctx->H4State = H4WaitType;
        Ctx->H4Pos   = 0;
      } else if (BodyLen == 0u) {
        BthxDeliverCompletedPacket (Ctx, Ctx->H4Type, Ctx->H4Buf, Ctx->H4Pos);
        Ctx->H4State = H4WaitType;
        Ctx->H4Pos   = 0;
      } else {
        Ctx->H4State = H4WaitPayload;
      }
    }
    break;

  case H4WaitPayload:
    if (Ctx->H4Pos < sizeof (Ctx->H4Buf)) {
      Ctx->H4Buf[Ctx->H4Pos++] = Byte;
    }
    if (Ctx->H4Pos >= Ctx->H4Expect) {
      if (Ctx->H4Type == HciPacketEvent || Ctx->H4Type == HciPacketAclData) {
        BthxDeliverCompletedPacket (Ctx, Ctx->H4Type, Ctx->H4Buf, Ctx->H4Pos);
      }
      Ctx->H4State = H4WaitType;
      Ctx->H4Pos   = 0;
    }
    break;
  }
}

static VOID
BthxSetTxIrqMasked (PBT_CONTEXT Ctx, BOOLEAN Masked)
{
  if (Ctx->Interrupt == NULL || Ctx->Uart == NULL) {
    return;
  }
  WdfInterruptAcquireLock (Ctx->Interrupt);
  Field32 (Ctx->Uart, UART_UINTM, UART_INT_TXD, Masked ? UART_INT_TXD : 0u);
  WdfInterruptReleaseLock (Ctx->Interrupt);
}

static VOID
BthxPumpTx (PBT_CONTEXT Ctx)
{
  KIRQL OldIrql;
  WDFREQUEST DoneReqs[BT_TX_QUEUE_SLOTS];
  ULONG DoneBytes[BT_TX_QUEUE_SLOTS];
  ULONG DoneCount = 0;
  BOOLEAN NeedTxIrq = FALSE;
  ULONG i;

  KeAcquireSpinLock (&Ctx->TxLock, &OldIrql);
  while (Ctx->TxCount > 0u && Ctx->BthxActive != 0) {
    BT_TX_SLOT *Slot = &Ctx->TxRing[Ctx->TxHead];
    while (Slot->Sent < Slot->TotalLen) {
      if ((Read32 (Ctx->Uart, UART_UFSTAT) & UFSTAT_TX_FULL) != 0u) {
        NeedTxIrq = TRUE;
        goto StopPump;
      }
      Write8 (Ctx->Uart, UART_UTXH, Slot->WireBuf[Slot->Sent++]);
    }
    if (Slot->OutWritten != NULL) {
      *Slot->OutWritten = Slot->DataLen;
    }
    DoneReqs[DoneCount]  = Slot->Request;
    DoneBytes[DoneCount] = sizeof (ULONG);
    DoneCount++;
    Slot->Request = NULL;
    Ctx->TxHead   = (Ctx->TxHead + 1u) % BT_TX_QUEUE_SLOTS;
    Ctx->TxCount--;
  }
StopPump:
  KeReleaseSpinLock (&Ctx->TxLock, OldIrql);

  BthxSetTxIrqMasked (Ctx, !NeedTxIrq);

  for (i = 0; i < DoneCount; i++) {
    WdfRequestCompleteWithInformation (DoneReqs[i], STATUS_SUCCESS, DoneBytes[i]);
  }
}

BOOLEAN
BthxInterruptIsr (WDFINTERRUPT Interrupt, ULONG MessageID)
{
  PBT_CONTEXT Ctx = GetBtContext (WdfInterruptGetDevice (Interrupt));
  ULONG Uintp;
  ULONG Guard = 512u;

  UNREFERENCED_PARAMETER (MessageID);

  if (Ctx->BthxActive == 0 || Ctx->Uart == NULL) {
    return FALSE;
  }

  Uintp = Read32 (Ctx->Uart, UART_UINTP) & UART_INT_ALL;
  if (Uintp == 0u) {
    return FALSE;
  }

  if ((Uintp & (UART_INT_RXD | UART_INT_ERR)) != 0u) {
    while (Guard-- > 0u && UartRxCount (Ctx->Uart) != 0u) {
      (VOID)Read32 (Ctx->Uart, UART_UERSTAT);
      {
        UCHAR Byte = Read8 (Ctx->Uart, UART_URXH);
        ULONG Next = (Ctx->RawHead + 1u) % BT_RAW_RX_SIZE;
        if (Next != Ctx->RawTail) {
          Ctx->RawRx[Ctx->RawHead] = Byte;
          Ctx->RawHead = Next;
        } else {
          Ctx->RxOverruns++;
        }
      }
    }
  }

  if ((Uintp & UART_INT_TXD) != 0u) {
    // Mask level-triggered TXD until DPC drains/re-arms TX FIFO.
    Field32 (Ctx->Uart, UART_UINTM, UART_INT_TXD, UART_INT_TXD);
    Ctx->TxIrqSignal = TRUE;
  }

  Write32 (Ctx->Uart, UART_UINTP, Uintp);
  WdfInterruptQueueDpcForIsr (Interrupt);
  return TRUE;
}

VOID
BthxInterruptDpc (WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
  PBT_CONTEXT Ctx = GetBtContext (WdfInterruptGetDevice (Interrupt));
  UCHAR Batch[256];
  ULONG Count = 0;
  BOOLEAN DoTx = FALSE;
  ULONG i;

  UNREFERENCED_PARAMETER (AssociatedObject);

  if (Ctx->BthxActive == 0) {
    return;
  }

  for (;;) {
    Count = 0;
    WdfInterruptAcquireLock (Interrupt);
    while (Count < sizeof (Batch) && Ctx->RawTail != Ctx->RawHead) {
      Batch[Count++] = Ctx->RawRx[Ctx->RawTail];
      Ctx->RawTail = (Ctx->RawTail + 1u) % BT_RAW_RX_SIZE;
    }
    if (Ctx->TxIrqSignal) {
      Ctx->TxIrqSignal = FALSE;
      DoTx = TRUE;
    }
    WdfInterruptReleaseLock (Interrupt);

    for (i = 0; i < Count; i++) {
      BthxFeedH4Byte (Ctx, Batch[i]);
    }
    if (Count < sizeof (Batch)) {
      break;
    }
  }

  if (DoTx) {
    BthxPumpTx (Ctx);
  }
}

NTSTATUS
BthxInterruptDisable (WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice)
{
  PBT_CONTEXT Ctx = GetBtContext (AssociatedDevice);

  UNREFERENCED_PARAMETER (Interrupt);
  if (Ctx->Uart != NULL) {
    Write32 (Ctx->Uart, UART_UINTM, UART_INT_ALL);
    Write32 (Ctx->Uart, UART_UINTP, UART_INT_ALL);
  }
  return STATUS_SUCCESS;
}

VOID
BthxReadCanceled (WDFQUEUE Queue, WDFREQUEST Request)
{
  UNREFERENCED_PARAMETER (Queue);
  WdfRequestComplete (Request, STATUS_CANCELLED);
}

static VOID
BthxHandleReadHci (PBT_CONTEXT Ctx, WDFREQUEST Request)
{
  PVOID InBuf = NULL, OutBuf = NULL;
  ULONG InLen = 0, OutLen = 0;
  UCHAR PktType;
  NTSTATUS St;
  KIRQL OldIrql;
  BOOLEAN Popped = FALSE;
  UCHAR LocalBuf[BT_MAX_ACL_SIZE + 8u];
  ULONG LocalLen = 0;

  St = BthxGetBuffers (Ctx, Request, &InBuf, &InLen, &OutBuf, &OutLen);
  if (!NT_SUCCESS (St) || InBuf == NULL || InLen < sizeof (UCHAR) || OutBuf == NULL) {
    WdfRequestComplete (Request, NT_SUCCESS (St) ? STATUS_INVALID_PARAMETER : St);
    return;
  }

  PktType = *(const UCHAR *)InBuf;
  if (PktType != HciPacketEvent && PktType != HciPacketAclData) {
    WdfRequestComplete (Request, STATUS_INVALID_PARAMETER);
    return;
  }

  KeAcquireSpinLock (&Ctx->RxLock, &OldIrql);
  if (PktType == HciPacketEvent && Ctx->EvtCount > 0u) {
    BT_EVT_SLOT *Slot = &Ctx->EvtRing[Ctx->EvtHead];
    LocalLen = Slot->Len;
    if (OutLen >= (FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + LocalLen)) {
      RtlCopyMemory (LocalBuf, Slot->Data, LocalLen);
      Ctx->EvtHead = (Ctx->EvtHead + 1u) % BT_RX_EVT_SLOTS;
      Ctx->EvtCount--;
      Popped = TRUE;
    } else {
      KeReleaseSpinLock (&Ctx->RxLock, OldIrql);
      WdfRequestComplete (Request, STATUS_BUFFER_TOO_SMALL);
      return;
    }
  } else if (PktType == HciPacketAclData && Ctx->AclCount > 0u) {
    BT_ACL_SLOT *Slot = &Ctx->AclRing[Ctx->AclHead];
    LocalLen = Slot->Len;
    if (OutLen >= (FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + LocalLen)) {
      RtlCopyMemory (LocalBuf, Slot->Data, LocalLen);
      Ctx->AclHead = (Ctx->AclHead + 1u) % BT_RX_ACL_SLOTS;
      Ctx->AclCount--;
      Popped = TRUE;
    } else {
      KeReleaseSpinLock (&Ctx->RxLock, OldIrql);
      WdfRequestComplete (Request, STATUS_BUFFER_TOO_SMALL);
      return;
    }
  } else {
    WDFQUEUE TargetQ = (PktType == HciPacketEvent) ? Ctx->ReadEvtQueue : Ctx->ReadAclQueue;
    St = WdfRequestForwardToIoQueue (Request, TargetQ);
    KeReleaseSpinLock (&Ctx->RxLock, OldIrql);
    if (!NT_SUCCESS (St)) {
      WdfRequestComplete (Request, St);
    }
    return;
  }
  KeReleaseSpinLock (&Ctx->RxLock, OldIrql);

  if (Popped) {
    PBTHX_HCI_READ_WRITE_CONTEXT Rw = (PBTHX_HCI_READ_WRITE_CONTEXT)OutBuf;
    ULONG Total = FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + LocalLen;
    Rw->DataLen = LocalLen;
    Rw->Type    = PktType;
    RtlCopyMemory (Rw->Data, LocalBuf, LocalLen);
    if (Ctx->StatReads < 8u) {
      TRACE_BT ("BTHX READ(q) #%lu type=%u len=%lu id=0x%02x",
                Ctx->StatReads + 1u, PktType, LocalLen, (LocalLen > 0u) ? LocalBuf[0] : 0u);
    }
    Ctx->StatReads++;
    WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, Total);
  }
}

static VOID
BthxHandleWriteHci (PBT_CONTEXT Ctx, WDFREQUEST Request)
{
  PVOID InBuf = NULL, OutBuf = NULL;
  ULONG InLen = 0, OutLen = 0;
  PBTHX_HCI_READ_WRITE_CONTEXT Rw;
  NTSTATUS St;
  KIRQL OldIrql;

  St = BthxGetBuffers (Ctx, Request, &InBuf, &InLen, &OutBuf, &OutLen);
  if (!NT_SUCCESS (St) || InBuf == NULL || OutBuf == NULL ||
      InLen < FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) ||
      OutLen < sizeof (ULONG)) {
    WdfRequestComplete (Request, NT_SUCCESS (St) ? STATUS_INVALID_PARAMETER : St);
    return;
  }

  Rw = (PBTHX_HCI_READ_WRITE_CONTEXT)InBuf;
  if ((Rw->Type != HciPacketCommand && Rw->Type != HciPacketAclData) ||
      Rw->DataLen == 0u ||
      (Rw->DataLen + 1u) > BT_TX_BUF_SIZE ||
      InLen < (FIELD_OFFSET (BTHX_HCI_READ_WRITE_CONTEXT, Data) + Rw->DataLen)) {
    WdfRequestComplete (Request, STATUS_INVALID_PARAMETER);
    return;
  }

  KeAcquireSpinLock (&Ctx->TxLock, &OldIrql);
  if (Ctx->TxCount >= BT_TX_QUEUE_SLOTS) {
    KeReleaseSpinLock (&Ctx->TxLock, OldIrql);
    Ctx->StatIoErr++;
    WdfRequestComplete (Request, STATUS_INSUFFICIENT_RESOURCES);
    return;
  }
  {
    BT_TX_SLOT *Slot = &Ctx->TxRing[Ctx->TxTail];
    Slot->Request    = Request;
    Slot->OutWritten = (PULONG)OutBuf;
    Slot->DataLen    = Rw->DataLen;
    Slot->TotalLen   = Rw->DataLen + 1u;
    Slot->Sent       = 0u;
    Slot->WireBuf[0] = Rw->Type;
    RtlCopyMemory (&Slot->WireBuf[1], Rw->Data, Rw->DataLen);
    Ctx->TxTail = (Ctx->TxTail + 1u) % BT_TX_QUEUE_SLOTS;
    Ctx->TxCount++;
  }
  if (Ctx->StatWrites < 8u) {
    USHORT Op = (Rw->Type == HciPacketCommand && Rw->DataLen >= 2u)
                  ? ((USHORT)Rw->Data[0] | ((USHORT)Rw->Data[1] << 8)) : 0u;
    TRACE_BT ("BTHX WRITE #%lu type=%u len=%lu op=0x%04x",
              Ctx->StatWrites + 1u, Rw->Type, Rw->DataLen, Op);
  }
  Ctx->StatWrites++;
  KeReleaseSpinLock (&Ctx->TxLock, OldIrql);

  BthxPumpTx (Ctx);
}

static VOID
BthxDispatchIoctl (WDFQUEUE Queue, WDFREQUEST Request, ULONG IoControlCode)
{
  PBT_CONTEXT Ctx = GetPdoContext (WdfIoQueueGetDevice (Queue))->Parent;
  PVOID InBuf = NULL, OutBuf = NULL;
  ULONG InLen = 0, OutLen = 0;
  NTSTATUS St;

  switch (IoControlCode) {
  case IOCTL_BTHX_GET_VERSION:
    St = BthxGetBuffers (Ctx, Request, &InBuf, &InLen, &OutBuf, &OutLen);
    if (!NT_SUCCESS (St) || OutBuf == NULL || OutLen < sizeof (BTHX_VERSION)) {
      WdfRequestComplete (Request, NT_SUCCESS (St) ? STATUS_BUFFER_TOO_SMALL : St);
      return;
    }
    RtlCopyMemory (OutBuf, &Microsoft_BTHX_DDI_Version, sizeof (BTHX_VERSION));
    TRACE_BT ("BTHX GET_VERSION -> 0x%lx", Microsoft_BTHX_DDI_Version.Version);
    WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, sizeof (BTHX_VERSION));
    return;

  case IOCTL_BTHX_SET_VERSION:
    St = BthxGetBuffers (Ctx, Request, &InBuf, &InLen, &OutBuf, &OutLen);
    if (!NT_SUCCESS (St) || InBuf == NULL || InLen < sizeof (BTHX_VERSION)) {
      WdfRequestComplete (Request, NT_SUCCESS (St) ? STATUS_INVALID_PARAMETER : St);
      return;
    }
    {
      PBTHX_VERSION Ver = (PBTHX_VERSION)InBuf;
      TRACE_BT ("BTHX SET_VERSION <- 0x%lx", Ver->Version);
      WdfRequestComplete (Request,
                          (Ver->Version == BTHX_DDI_VERSION_1) ? STATUS_SUCCESS
                                                               : STATUS_INVALID_PARAMETER);
    }
    return;

  case IOCTL_BTHX_QUERY_CAPABILITIES:
    St = BthxGetBuffers (Ctx, Request, &InBuf, &InLen, &OutBuf, &OutLen);
    if (!NT_SUCCESS (St) || OutBuf == NULL || OutLen < sizeof (BTHX_CAPABILITIES)) {
      WdfRequestComplete (Request, NT_SUCCESS (St) ? STATUS_BUFFER_TOO_SMALL : St);
      return;
    }
    {
      PBTHX_CAPABILITIES Cap = (PBTHX_CAPABILITIES)OutBuf;
      RtlZeroMemory (Cap, sizeof (*Cap));
      Cap->MaxAclTransferInSize = BT_MAX_ACL_SIZE;
      Cap->ScoSupport           = ScoSupportHCIBypass;
      Cap->MaxScoChannels       = 1u;
      Cap->IsDeviceIdleCapable  = FALSE;
      Cap->IsDeviceWakeCapable  = FALSE;
      TRACE_BT ("BTHX QUERY_CAPABILITIES acl=%lu sco=%d ch=%lu",
                Cap->MaxAclTransferInSize, (int)Cap->ScoSupport, Cap->MaxScoChannels);
      WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, sizeof (BTHX_CAPABILITIES));
    }
    return;

  case IOCTL_BTHX_WRITE_HCI:
    BthxHandleWriteHci (Ctx, Request);
    return;

  case IOCTL_BTHX_READ_HCI:
    BthxHandleReadHci (Ctx, Request);
    return;

  default:
    TRACE_BT ("BTHX unknown ioctl=0x%08lx", IoControlCode);
    WdfRequestComplete (Request, STATUS_NOT_SUPPORTED);
    return;
  }
}

VOID
BthxIoDeviceControl (
  WDFQUEUE Queue,
  WDFREQUEST Request,
  size_t OutputBufferLength,
  size_t InputBufferLength,
  ULONG IoControlCode
  )
{
  UNREFERENCED_PARAMETER (OutputBufferLength);
  UNREFERENCED_PARAMETER (InputBufferLength);
  BthxDispatchIoctl (Queue, Request, IoControlCode);
}

VOID
BthxIoInternalDeviceControl (
  WDFQUEUE Queue,
  WDFREQUEST Request,
  size_t OutputBufferLength,
  size_t InputBufferLength,
  ULONG IoControlCode
  )
{
  UNREFERENCED_PARAMETER (OutputBufferLength);
  UNREFERENCED_PARAMETER (InputBufferLength);
  BthxDispatchIoctl (Queue, Request, IoControlCode);
}

NTSTATUS
BthxStartAndCreatePdo (PBT_CONTEXT Ctx)
{
  PWDFDEVICE_INIT PdoInit = NULL;
  WDF_OBJECT_ATTRIBUTES Attr;
  WDF_DEVICE_PNP_CAPABILITIES PnpCaps;
  WDF_IO_QUEUE_CONFIG QCfg;
  WDFDEVICE Pdo = NULL;
  WDFQUEUE DefQ = NULL;
  DECLARE_CONST_UNICODE_STRING (DevId, L"EXYNOSBT\\BCM4354");
  DECLARE_CONST_UNICODE_STRING (CompatId, L"MS_BTHX_BTHMINI");
  DECLARE_CONST_UNICODE_STRING (InstId, L"0");
  DECLARE_CONST_UNICODE_STRING (DevDesc, L"Broadcom BCM4354 Bluetooth UART Radio");
  NTSTATUS St;

  if (Ctx->Interrupt == NULL) {
    TRACE_BT ("%s", "B3 skipped: no UART0 interrupt resource");
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }
  if (Ctx->ChildPdo != NULL) {
    return STATUS_SUCCESS;
  }

  // Prepare RX/TX queues before arming UART0 interrupts.
  WDF_IO_QUEUE_CONFIG_INIT (&QCfg, WdfIoQueueDispatchManual);
  QCfg.EvtIoCanceledOnQueue = BthxReadCanceled;
  St = WdfIoQueueCreate (Ctx->Device, &QCfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->ReadEvtQueue);
  if (!NT_SUCCESS (St)) {
    return St;
  }
  St = WdfIoQueueCreate (Ctx->Device, &QCfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->ReadAclQueue);
  if (!NT_SUCCESS (St)) {
    return St;
  }

  // Switch UART0 into FIFO interrupt mode (GSI 83).
  Write32 (Ctx->Uart, UART_UINTM, UART_INT_ALL);
  Write32 (Ctx->Uart, UART_UINTP, UART_INT_ALL);
  Write32 (Ctx->Uart, UART_UCON, UCON_IRQ_RXTX);
  Write32 (Ctx->Uart, UART_UFCON, UFCON_B3_IRQ);
  Ctx->H4State = H4WaitType;
  Ctx->H4Pos   = 0;
  InterlockedExchange (&Ctx->BthxActive, 1);

  WdfInterruptAcquireLock (Ctx->Interrupt);
  Write32 (Ctx->Uart, UART_UINTP, UART_INT_ALL);
  Write32 (Ctx->Uart, UART_UINTM, (UART_INT_ALL & ~(UART_INT_RXD | UART_INT_ERR)));
  WdfInterruptReleaseLock (Ctx->Interrupt);

  PdoInit = WdfPdoInitAllocate (Ctx->Device);
  if (PdoInit == NULL) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  WdfDeviceInitSetDeviceType (PdoInit, FILE_DEVICE_BLUETOOTH);
  St = WdfPdoInitAssignDeviceID (PdoInit, &DevId);
  if (NT_SUCCESS (St)) St = WdfPdoInitAddHardwareID (PdoInit, &DevId);
  if (NT_SUCCESS (St)) St = WdfPdoInitAddCompatibleID (PdoInit, &CompatId);
  if (NT_SUCCESS (St)) St = WdfPdoInitAssignInstanceID (PdoInit, &InstId);
  if (NT_SUCCESS (St)) St = WdfPdoInitAddDeviceText (PdoInit, &DevDesc, &DevDesc, 0x0409);
  if (NT_SUCCESS (St)) WdfPdoInitSetDefaultLocale (PdoInit, 0x0409);
  if (!NT_SUCCESS (St)) {
    WdfDeviceInitFree (PdoInit);
    return St;
  }

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attr, BT_PDO_CONTEXT);
  Attr.ExecutionLevel = WdfExecutionLevelDispatch;
  St = WdfDeviceCreate (&PdoInit, &Attr, &Pdo);
  if (!NT_SUCCESS (St)) {
    return St;
  }
  GetPdoContext (Pdo)->Parent = Ctx;

  WDF_DEVICE_PNP_CAPABILITIES_INIT (&PnpCaps);
  PnpCaps.Removable     = WdfFalse;
  PnpCaps.SilentInstall = WdfTrue;
  PnpCaps.UniqueID      = WdfTrue;
  WdfDeviceSetPnpCapabilities (Pdo, &PnpCaps);

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (&QCfg, WdfIoQueueDispatchParallel);
  QCfg.EvtIoDeviceControl         = BthxIoDeviceControl;
  QCfg.EvtIoInternalDeviceControl = BthxIoInternalDeviceControl;
  St = WdfIoQueueCreate (Pdo, &QCfg, WDF_NO_OBJECT_ATTRIBUTES, &DefQ);
  if (!NT_SUCCESS (St)) {
    return St;
  }

  St = WdfFdoAddStaticChild (Ctx->Device, Pdo);
  if (!NT_SUCCESS (St)) {
    return St;
  }

  Ctx->ChildPdo = Pdo;
  TRACE_BT ("%s", "PDO EXYNOSBT\\BCM4354 (compat MS_BTHX_BTHMINI) added");
  return STATUS_SUCCESS;
}

VOID
BthxStopTransport (PBT_CONTEXT Ctx)
{
  KIRQL OldIrql;

  InterlockedExchange (&Ctx->BthxActive, 0);
  if (Ctx->Interrupt != NULL && Ctx->Uart != NULL) {
    WdfInterruptAcquireLock (Ctx->Interrupt);
    Write32 (Ctx->Uart, UART_UINTM, UART_INT_ALL);
    Write32 (Ctx->Uart, UART_UINTP, UART_INT_ALL);
    WdfInterruptReleaseLock (Ctx->Interrupt);
  }

  if (Ctx->ReadEvtQueue != NULL) {
    WdfIoQueuePurgeSynchronously (Ctx->ReadEvtQueue);
  }
  if (Ctx->ReadAclQueue != NULL) {
    WdfIoQueuePurgeSynchronously (Ctx->ReadAclQueue);
  }

  KeAcquireSpinLock (&Ctx->TxLock, &OldIrql);
  while (Ctx->TxCount > 0u) {
    BT_TX_SLOT *Slot = &Ctx->TxRing[Ctx->TxHead];
    WDFREQUEST Req = Slot->Request;
    Slot->Request = NULL;
    Ctx->TxHead = (Ctx->TxHead + 1u) % BT_TX_QUEUE_SLOTS;
    Ctx->TxCount--;
    KeReleaseSpinLock (&Ctx->TxLock, OldIrql);
    if (Req != NULL) {
      WdfRequestComplete (Req, STATUS_CANCELLED);
    }
    KeAcquireSpinLock (&Ctx->TxLock, &OldIrql);
  }
  KeReleaseSpinLock (&Ctx->TxLock, OldIrql);
}
