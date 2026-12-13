/** @file
  exynosbtn : boutons physiques du SM-T700 (Power, Home, Vol+, Vol-) comme
  peripherique HID pour Windows RT 8.1 (KMDF 1.13). Samsungurface, Claude, 13/12/2026.

  - Pile : mshidkmdf (fonction) + ce filtre inferieur, sur ACPI\PNP0C40 (BTNS de la
    DSDT). Windows RT 8.1 n'a pas de pilote integre pour PNP0C40.
  - Ressources (ordre DSDT) : 4 GpioInt Edge ActiveBoth PullUp, broches exynosgpio
    18 = GPX2(2) Power, 37 = GPX0(5) Home, 26 = GPX0(2) Vol+, 27 = GPX0(3) Vol-.
  - Chaque front declenche une ISR passive qui relit le niveau reel des quatre
    boutons dans GPX0DAT / GPX2DAT (actif bas) : aucun etat perdu si un front
    manque, aucun I/O GPIO necessaire.
  - Rapports HID (trois collections, IDs 1-3) :
      1 clavier         : Home -> touche Windows gauche (ecran Demarrer)
      2 consommateur    : Vol+ / Vol- (Volume Increment / Decrement)
      3 controle systeme : Power -> System Power Down (action du bouton
                           d'alimentation de Windows)
  - Journal dans le log USB, etat dans Enum\ACPI\PNP0C40\0\Device Parameters.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>
#include "oslog.h"

#define GPIO_RT_PAGE   0x13400000U
#define GPX0_DAT       (0xC04 / 4)
#define GPX2_DAT       (0xC44 / 4)

enum { BTN_POWER, BTN_HOME, BTN_VOLUP, BTN_VOLDOWN, BTN_COUNT };
static const char *mNames[BTN_COUNT] = { "Power", "Home", "Vol+", "Vol-" };

#define REPORTID_KEYBOARD  1
#define REPORTID_CONSUMER  2
#define REPORTID_SYSTEM    3

#include <pshpack1.h>
typedef struct { UCHAR ReportId; UCHAR Modifiers; UCHAR Reserved; UCHAR Keys[6]; } KBD_REPORT;
typedef struct { UCHAR ReportId; UCHAR Bits; } BITS_REPORT;
#include <poppack.h>

static UCHAR mReportDescriptor[] = {
  /* 1 : clavier, touche Windows (Left GUI) */
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x06,        // Usage (Keyboard)
  0xA1, 0x01,        // Collection (Application)
  0x85, REPORTID_KEYBOARD,
  0x05, 0x07,        //   Usage Page (Keyboard)
  0x19, 0xE0,        //   Usage Minimum (Left Control)
  0x29, 0xE7,        //   Usage Maximum (Right GUI)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x08,        //   Report Count (8)
  0x81, 0x02,        //   Input (Data,Var,Abs)    modificateurs
  0x75, 0x08,        //   Report Size (8)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x03,        //   Input (Cnst)            reserve
  0x75, 0x08,        //   Report Size (8)
  0x95, 0x06,        //   Report Count (6)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x65,        //   Logical Maximum (101)
  0x19, 0x00,        //   Usage Minimum (0)
  0x29, 0x65,        //   Usage Maximum (101)
  0x81, 0x00,        //   Input (Data,Array)      touches
  0xC0,              // End Collection
  /* 2 : consommateur, volume */
  0x05, 0x0C,        // Usage Page (Consumer)
  0x09, 0x01,        // Usage (Consumer Control)
  0xA1, 0x01,        // Collection (Application)
  0x85, REPORTID_CONSUMER,
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x02,        //   Report Count (2)
  0x09, 0xE9,        //   Usage (Volume Increment)
  0x09, 0xEA,        //   Usage (Volume Decrement)
  0x81, 0x02,        //   Input (Data,Var,Abs)
  0x95, 0x06,        //   Report Count (6)
  0x81, 0x03,        //   Input (Cnst)
  0xC0,              // End Collection
  /* 3 : controle systeme, alimentation */
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x80,        // Usage (System Control)
  0xA1, 0x01,        // Collection (Application)
  0x85, REPORTID_SYSTEM,
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x01,        //   Report Count (1)
  0x09, 0x81,        //   Usage (System Power Down)
  0x81, 0x02,        //   Input (Data,Var,Abs)
  0x95, 0x07,        //   Report Count (7)
  0x81, 0x03,        //   Input (Cnst)
  0xC0,              // End Collection
};

static HID_DESCRIPTOR mHidDescriptor = {
  sizeof (HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 1,
  { { 0x22, sizeof (mReportDescriptor) } }
};

typedef struct {
  WDFQUEUE           ReportQueue;
  WDFSPINLOCK        Lock;
  WDFKEY             Key;
  WDFINTERRUPT       Interrupt[BTN_COUNT];
  ULONG              IntCount;
  volatile ULONG    *Gpio;
  BOOLEAN            Ready;
  BOOLEAN            State[BTN_COUNT];
  /* rapports en attente de lecteur (file circulaire courte) */
  UCHAR              Pending[16][sizeof (KBD_REPORT)];
  ULONG              PendingLen[16];
  ULONG              Head, Tail;
  ULONG              Irqs, Sent, Ioctls;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (DEVICE_CONTEXT, GetCtx)

DRIVER_INITIALIZE                           DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD                   EvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL EvtInternalDeviceControl;
EVT_WDF_INTERRUPT_ISR                       EvtIsr;

static VOID RegU (PDEVICE_CONTEXT C, PCWSTR Name, ULONG V)
{
  UNICODE_STRING N; if (C->Key == NULL) return;
  RtlInitUnicodeString (&N, Name); WdfRegistryAssignULong (C->Key, &N, V);
}

/* Niveau reel des boutons (actif bas, pull-up). */
static VOID ReadButtons (PDEVICE_CONTEXT C, BOOLEAN Now[BTN_COUNT])
{
  ULONG X0 = C->Gpio[GPX0_DAT], X2 = C->Gpio[GPX2_DAT];
  Now[BTN_POWER]   = (X2 & (1u << 2)) == 0;
  Now[BTN_HOME]    = (X0 & (1u << 5)) == 0;
  Now[BTN_VOLUP]   = (X0 & (1u << 2)) == 0;
  Now[BTN_VOLDOWN] = (X0 & (1u << 3)) == 0;
}

/* Livre un rapport au premier IOCTL_HID_READ_REPORT en attente, sinon le garde. */
static VOID Deliver (PDEVICE_CONTEXT C, PVOID Report, ULONG Len)
{
  WDFREQUEST Request; WDFMEMORY Memory; NTSTATUS S;
  WdfSpinLockAcquire (C->Lock);
  S = WdfIoQueueRetrieveNextRequest (C->ReportQueue, &Request);
  if (!NT_SUCCESS (S)) {
    if (((C->Head + 1) % 16) != C->Tail) {
      RtlCopyMemory (C->Pending[C->Head], Report, Len); C->PendingLen[C->Head] = Len;
      C->Head = (C->Head + 1) % 16;
    }
    WdfSpinLockRelease (C->Lock);
    return;
  }
  WdfSpinLockRelease (C->Lock);
  C->Sent++;
  if (NT_SUCCESS (WdfRequestRetrieveOutputMemory (Request, &Memory)) &&
      NT_SUCCESS (WdfMemoryCopyFromBuffer (Memory, 0, Report, Len)))
    WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, Len);
  else
    WdfRequestComplete (Request, STATUS_BUFFER_TOO_SMALL);
}

static VOID SendState (PDEVICE_CONTEXT C, const BOOLEAN Changed[BTN_COUNT])
{
  if (Changed[BTN_HOME]) {
    KBD_REPORT K; RtlZeroMemory (&K, sizeof (K));
    K.ReportId = REPORTID_KEYBOARD; K.Modifiers = C->State[BTN_HOME] ? 0x08 : 0;   /* bit 3 = Left GUI */
    Deliver (C, &K, sizeof (K));
  }
  if (Changed[BTN_VOLUP] || Changed[BTN_VOLDOWN]) {
    BITS_REPORT B; B.ReportId = REPORTID_CONSUMER;
    B.Bits = (UCHAR)((C->State[BTN_VOLUP] ? 1 : 0) | (C->State[BTN_VOLDOWN] ? 2 : 0));
    Deliver (C, &B, sizeof (B));
  }
  if (Changed[BTN_POWER]) {
    BITS_REPORT B; B.ReportId = REPORTID_SYSTEM; B.Bits = C->State[BTN_POWER] ? 1 : 0;
    Deliver (C, &B, sizeof (B));
  }
}

BOOLEAN EvtIsr (WDFINTERRUPT Interrupt, ULONG MessageId)
{
  PDEVICE_CONTEXT C = GetCtx (WdfInterruptGetDevice (Interrupt));
  BOOLEAN Now[BTN_COUNT], Changed[BTN_COUNT], Any = FALSE;
  LARGE_INTEGER T;
  UNREFERENCED_PARAMETER (MessageId);
  C->Irqs++;
  if (!C->Ready || C->Gpio == NULL) return TRUE;
  T.QuadPart = -10 * 10000;                 /* anti-rebond 10 ms (ISR passive) */
  KeDelayExecutionThread (KernelMode, FALSE, &T);
  ReadButtons (C, Now);
  for (ULONG i = 0; i < BTN_COUNT; i++) {
    Changed[i] = (Now[i] != C->State[i]);
    if (Changed[i]) {
      C->State[i] = Now[i]; Any = TRUE;
      OsLog ("exynosbtn: %s %s (IRQ %lu)", mNames[i], Now[i] ? "appuye" : "relache", C->Irqs);
    }
  }
  if (Any) SendState (C, Changed);
  else if (C->Irqs <= 20) OsLog ("exynosbtn: IRQ %lu sans changement", C->Irqs);
  return TRUE;
}

static NTSTATUS CopyToOutput (WDFREQUEST Request, PVOID Data, size_t Length)
{
  WDFMEMORY Memory; size_t Size; NTSTATUS Status = WdfRequestRetrieveOutputMemory (Request, &Memory);
  if (!NT_SUCCESS (Status)) return Status;
  WdfMemoryGetBuffer (Memory, &Size);
  if (Size < Length) return STATUS_BUFFER_TOO_SMALL;
  Status = WdfMemoryCopyFromBuffer (Memory, 0, Data, Length);
  if (NT_SUCCESS (Status)) WdfRequestSetInformation (Request, Length);
  return Status;
}

VOID EvtInternalDeviceControl (WDFQUEUE Queue, WDFREQUEST Request, size_t Out, size_t In, ULONG Code)
{
  PDEVICE_CONTEXT C = GetCtx (WdfIoQueueGetDevice (Queue));
  HID_DEVICE_ATTRIBUTES A; NTSTATUS Status;
  UCHAR Buf[sizeof (KBD_REPORT)]; ULONG Len = 0; BOOLEAN Have = FALSE;
  if (C->Ioctls < 20) { C->Ioctls++; OsLog ("exynosbtn: ioctl 0x%08lx (in %Iu, out %Iu)", Code, In, Out); }
  switch (Code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: Status = CopyToOutput (Request, &mHidDescriptor, sizeof (mHidDescriptor)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: Status = CopyToOutput (Request, mReportDescriptor, sizeof (mReportDescriptor)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
      RtlZeroMemory (&A, sizeof (A)); A.Size = sizeof (A); A.VendorID = 0x04E8; A.ProductID = 0x7000; A.VersionNumber = 0x0100;
      Status = CopyToOutput (Request, &A, sizeof (A)); break;
    case IOCTL_HID_READ_REPORT:
      WdfSpinLockAcquire (C->Lock);
      if (C->Tail != C->Head) {
        Len = C->PendingLen[C->Tail]; RtlCopyMemory (Buf, C->Pending[C->Tail], Len);
        C->Tail = (C->Tail + 1) % 16; Have = TRUE; Status = STATUS_SUCCESS;
      } else {
        Status = WdfRequestForwardToIoQueue (Request, C->ReportQueue);
      }
      WdfSpinLockRelease (C->Lock);
      if (Have) { C->Sent++; Status = CopyToOutput (Request, Buf, Len); break; }
      if (NT_SUCCESS (Status)) return;
      break;
    case IOCTL_HID_SET_FEATURE: case IOCTL_HID_ACTIVATE_DEVICE: case IOCTL_HID_DEACTIVATE_DEVICE:
    case IOCTL_HID_SET_OUTPUT_REPORT:
      Status = STATUS_SUCCESS; break;
    default: Status = STATUS_NOT_SUPPORTED; break;
  }
  WdfRequestComplete (Request, Status);
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE BtnPrepare;
static NTSTATUS BtnPrepare (WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device); PHYSICAL_ADDRESS Pa; ULONG Ints = 0;
  UNREFERENCED_PARAMETER (Raw);
  if (!NT_SUCCESS (WdfDeviceOpenRegistryKey (Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &C->Key))) C->Key = NULL;
  for (ULONG i = 0; i < WdfCmResourceListGetCount (Trans); i++)
    if (WdfCmResourceListGetDescriptor (Trans, i)->Type == CmResourceTypeInterrupt) Ints++;
  Pa.QuadPart = GPIO_RT_PAGE;
  C->Gpio = (volatile ULONG *)MmMapIoSpace (Pa, 0x1000, MmNonCached);
  OsLog ("exynosbtn: %lu interruptions, GPIO %p", Ints, C->Gpio);
  RegU (C, L"Interrupts", Ints);
  return C->Gpio ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE BtnRelease;
static NTSTATUS BtnRelease (WDFDEVICE Device, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Trans);
  if (C->Gpio) { MmUnmapIoSpace ((PVOID)C->Gpio, 0x1000); C->Gpio = NULL; }
  if (C->Key) { WdfRegistryClose (C->Key); C->Key = NULL; }
  return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_ENTRY BtnEntry;
static NTSTATUS BtnEntry (WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Previous);
  if (C->Gpio) ReadButtons (C, C->State);   /* etat initial, sans rapport */
  C->Ready = TRUE;
  OsLog ("exynosbtn: pret (Power %u Home %u Vol+ %u Vol- %u)", C->State[0], C->State[1], C->State[2], C->State[3]);
  RegU (C, L"Step", 7);
  return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_EXIT BtnExit;
static NTSTATUS BtnExit (WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Target);
  C->Ready = FALSE;
  OsLog ("exynosbtn: D0 exit, IRQ %lu rapports %lu", C->Irqs, C->Sent);
  return STATUS_SUCCESS;
}

NTSTATUS EvtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS Pnp; WDF_OBJECT_ATTRIBUTES A; WDF_IO_QUEUE_CONFIG Q; WDF_INTERRUPT_CONFIG Ic;
  WDFDEVICE Dev; WDFQUEUE Queue; PDEVICE_CONTEXT C; NTSTATUS S;
  UNREFERENCED_PARAMETER (Driver);
  WdfFdoInitSetFilter (Init);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = BtnPrepare;
  Pnp.EvtDeviceReleaseHardware = BtnRelease;
  Pnp.EvtDeviceD0Entry = BtnEntry;
  Pnp.EvtDeviceD0Exit = BtnExit;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&A, DEVICE_CONTEXT);
  S = WdfDeviceCreate (&Init, &A, &Dev); if (!NT_SUCCESS (S)) return S;
  C = GetCtx (Dev);
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (&Q, WdfIoQueueDispatchParallel);
  Q.EvtIoInternalDeviceControl = EvtInternalDeviceControl;
  S = WdfIoQueueCreate (Dev, &Q, WDF_NO_OBJECT_ATTRIBUTES, &Queue); if (!NT_SUCCESS (S)) return S;
  WDF_IO_QUEUE_CONFIG_INIT (&Q, WdfIoQueueDispatchManual);
  S = WdfIoQueueCreate (Dev, &Q, WDF_NO_OBJECT_ATTRIBUTES, &C->ReportQueue); if (!NT_SUCCESS (S)) return S;
  WDF_OBJECT_ATTRIBUTES_INIT (&A); A.ParentObject = Dev;
  S = WdfSpinLockCreate (&A, &C->Lock); if (!NT_SUCCESS (S)) return S;
  /* Une WDFINTERRUPT par GpioInt de la DSDT ; KMDF les associe aux ressources
     d'interruption dans l'ordre. Les quatre partagent la meme ISR. */
  for (ULONG i = 0; i < BTN_COUNT; i++) {
    WDF_INTERRUPT_CONFIG_INIT (&Ic, EvtIsr, NULL); Ic.PassiveHandling = TRUE;
    S = WdfInterruptCreate (Dev, &Ic, WDF_NO_OBJECT_ATTRIBUTES, &C->Interrupt[i]);
    if (!NT_SUCCESS (S)) { OsLog ("exynosbtn: interruption %lu 0x%08lx", i, S); return S; }
    C->IntCount++;
  }
  return STATUS_SUCCESS;
}

NTSTATUS DriverEntry (PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
  WDF_DRIVER_CONFIG Cfg;
  OsLogInit (); OsLog ("exynosbtn: DriverEntry");
  WDF_DRIVER_CONFIG_INIT (&Cfg, EvtDeviceAdd);
  return WdfDriverCreate (Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
}
