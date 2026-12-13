/** @file
  rmi4hid : ecran tactile Synaptics RMI4 s5707 (SM-T700, I2C0 0x20, ATTN GPX1(6),
  ACPI\EXYN5020) comme digitaliseur HID multipoint pour Windows RT 8.1 (KMDF 1.13).
  Samsungurface, Claude, 11/12/2026.
  - Pile : mshidkmdf (fonction) + ce filtre inferieur qui repond aux IOCTL_HID_*
    (structure, descripteur et SendReport repris du mxt1664s de J0SH1X, domaine public).
  - Materiel : sequence de l'ancien TouchDxe (rails S2MPS11 LDO24/LDO32 via HSI2C3,
    broches I2C0, reset GPG1(1)) puis RMI4 : PDT page 0, F01 + F12, enregistrements
    doigts F12 de 8 octets (type, x lsb/msb, y lsb/msb, z, wx, wy), 1600 x 2560.
  - Interruption ATTN (GpioInt, niveau bas) traitee a PASSIVE_LEVEL : lecture du
    statut F01 (acquitte) puis des doigts F12.
  - Etat dans Enum\ACPI\EXYN5020\0\Device Parameters et dans le log USB.
**/
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <spb.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <ntstrsafe.h>
#include "oslog.h"

#define MAX_CONTACTS   10
#define TOUCH_MAX_X    1599
#define TOUCH_MAX_Y    2559
#define F12_RECORD     8
#define REPORTID_TOUCH     1
#define REPORTID_MAXCOUNT  2

#include <pshpack1.h>
typedef struct { UCHAR Tip; UCHAR ContactId; USHORT X; USHORT Y; } HID_CONTACT;
typedef struct { UCHAR ReportId; HID_CONTACT Contacts[MAX_CONTACTS]; UCHAR ContactCount; } HID_TOUCH_REPORT;
typedef struct { UCHAR ReportId; UCHAR MaxCount; } HID_MAXCOUNT_REPORT;
#include <poppack.h>

#define FINGER(n) \
    0x05, 0x0D,                    /*   Usage Page (Digitizer)          */ \
    0x09, 0x22,                    /*   Usage (Finger)                  */ \
    0xA1, 0x02,                    /*   Collection (Logical)            */ \
    0x15, 0x00,                    /*     Logical Minimum (0)           */ \
    0x25, 0x01,                    /*     Logical Maximum (1)           */ \
    0x75, 0x01,                    /*     Report Size (1)               */ \
    0x95, 0x01,                    /*     Report Count (1)              */ \
    0x09, 0x42,                    /*     Usage (Tip Switch)            */ \
    0x81, 0x02,                    /*     Input (Data,Var,Abs)          */ \
    0x95, 0x07,                    /*     Report Count (7)              */ \
    0x81, 0x03,                    /*     Input (Cnst,Var,Abs)          */ \
    0x75, 0x08,                    /*     Report Size (8)               */ \
    0x95, 0x01,                    /*     Report Count (1)              */ \
    0x25, MAX_CONTACTS - 1,        /*     Logical Maximum               */ \
    0x09, 0x51,                    /*     Usage (Contact Identifier)    */ \
    0x81, 0x02,                    /*     Input (Data,Var,Abs)          */ \
    0x05, 0x01,                    /*     Usage Page (Generic Desktop)  */ \
    0x75, 0x10,                    /*     Report Size (16)              */ \
    0x55, 0x0E,                    /*     Unit Exponent (-2)            */ \
    0x65, 0x11,                    /*     Unit (cm)                     */ \
    0x35, 0x00,                    /*     Physical Minimum (0)          */ \
    0x26, 0x3F, 0x06,              /*     Logical Maximum (1599)        */ \
    0x46, 0x6A, 0x04,              /*     Physical Maximum (1130)       */ \
    0x09, 0x30,                    /*     Usage (X)                     */ \
    0x81, 0x02,                    /*     Input (Data,Var,Abs)          */ \
    0x26, 0xFF, 0x09,              /*     Logical Maximum (2559)        */ \
    0x46, 0x12, 0x07,              /*     Physical Maximum (1810)       */ \
    0x09, 0x31,                    /*     Usage (Y)                     */ \
    0x81, 0x02,                    /*     Input (Data,Var,Abs)          */ \
    0xC0                           /*   End Collection                  */

static UCHAR mReportDescriptor[] = {
  0x05, 0x0D,                      // Usage Page (Digitizer)
  0x09, 0x04,                      // Usage (Touch Screen)
  0xA1, 0x01,                      // Collection (Application)
  0x85, REPORTID_TOUCH,            //   Report ID
  FINGER (0), FINGER (1), FINGER (2), FINGER (3), FINGER (4),
  FINGER (5), FINGER (6), FINGER (7), FINGER (8), FINGER (9),
  0x05, 0x0D,                      //   Usage Page (Digitizer)
  0x09, 0x54,                      //   Usage (Contact Count)
  0x75, 0x08,                      //   Report Size (8)
  0x95, 0x01,                      //   Report Count (1)
  0x15, 0x00,                      //   Logical Minimum (0)
  0x25, MAX_CONTACTS,              //   Logical Maximum
  0x81, 0x02,                      //   Input (Data,Var,Abs)
  0x85, REPORTID_MAXCOUNT,         //   Report ID
  0x09, 0x55,                      //   Usage (Contact Count Maximum)
  0x25, MAX_CONTACTS,              //   Logical Maximum
  0xB1, 0x02,                      //   Feature (Data,Var,Abs)
  0xC0,                            // End Collection
};

static HID_DESCRIPTOR mHidDescriptor = {
  sizeof (HID_DESCRIPTOR),
  0x21,                            // HID descriptor type
  0x0100,                          // HID 1.0
  0x00,                            // country
  1,
  { { 0x22, sizeof (mReportDescriptor) } }
};


typedef struct { BOOLEAN Active; BOOLEAN Down; USHORT X; USHORT Y; } FINGER_STATE;

typedef struct {
  WDFQUEUE      ReportQueue;
  WDFSPINLOCK   Lock;
  WDFIOTARGET   Spb;
  BOOLEAN       Opened;
  WDFKEY        Key;
  WDFINTERRUPT  Interrupt;
  LARGE_INTEGER Connection;
  UCHAR         CurPage;
  UCHAR         F01Data, F01Ctrl, F01Query, F12Data, F12Query, F12Mask, F12Off;
  BOOLEAN       Ready;
  FINGER_STATE  Fingers[MAX_CONTACTS];
  ULONG         Irqs, Delivered, Dropped, Ioctls, Useless, Throttled;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (DEVICE_CONTEXT, GetCtx)

DRIVER_INITIALIZE                           DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD                   EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE             EvtPrepareHardware;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL EvtInternalDeviceControl;
EVT_WDF_INTERRUPT_ISR                       EvtIsr;

static VOID RegU (PDEVICE_CONTEXT C, PCWSTR Name, ULONG V)
{
  UNICODE_STRING N; if (C->Key == NULL) return;
  RtlInitUnicodeString (&N, Name); WdfRegistryAssignULong (C->Key, &N, V);
}

static NTSTATUS SpbWrite (PDEVICE_CONTEXT C, PUCHAR Buf, ULONG Len)
{
  WDF_MEMORY_DESCRIPTOR In; ULONG_PTR Bytes; WDF_REQUEST_SEND_OPTIONS Opt;
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&In, Buf, Len);
  WDF_REQUEST_SEND_OPTIONS_INIT (&Opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
  WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT (&Opt, WDF_REL_TIMEOUT_IN_MS (500));
  return WdfIoTargetSendWriteSynchronously (C->Spb, NULL, &In, NULL, &Opt, &Bytes);
}
static NTSTATUS SetPage (PDEVICE_CONTEXT C, UCHAR Page)
{
  UCHAR B[2]; NTSTATUS S;
  if (C->CurPage == Page) return STATUS_SUCCESS;
  B[0] = 0xFF; B[1] = Page;
  S = SpbWrite (C, B, 2);
  if (NT_SUCCESS (S)) C->CurPage = Page;
  return S;
}
/* Lecture RMI4 : adresse 16 bits = page << 8 | registre ; ecriture du
   registre puis lecture en sequence (repeated start). */
static NTSTATUS RmiRead (PDEVICE_CONTEXT C, USHORT Addr, PVOID Buf, ULONG Len)
{
  UCHAR R; NTSTATUS S;
  SPB_TRANSFER_LIST_AND_ENTRIES (2) Seq;
  WDF_MEMORY_DESCRIPTOR In; ULONG_PTR Bytes; WDF_REQUEST_SEND_OPTIONS Opt;
  S = SetPage (C, (UCHAR)(Addr >> 8));
  if (!NT_SUCCESS (S)) return S;
  R = (UCHAR)Addr;
  SPB_TRANSFER_LIST_INIT (&Seq.List, 2);
  Seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionToDevice, 0, &R, 1);
  Seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionFromDevice, 0, Buf, Len);
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&In, &Seq, sizeof (Seq));
  WDF_REQUEST_SEND_OPTIONS_INIT (&Opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
  WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT (&Opt, WDF_REL_TIMEOUT_IN_MS (500));
  return WdfIoTargetSendIoctlSynchronously (C->Spb, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &In, NULL, &Opt, &Bytes);
}


/* ---- Sequence materielle de l'ancien TouchDxe (chagalllte build, tactile
   fonctionnel sur cette SM-T700) : rails S2MPS11 via HSI2C3, horloge et
   broches I2C0, sortie de reset GPG1(1). Valeurs identiques. ---- */
#define CMU_PERIC_PAGE   0x10020000U   /* CLKGATE_IP_PERIC = +0x950 */
#define GPB_PAGE         0x14010000U   /* GPB2_CON +0xA0, PUD +0xA8, GPB3_CON +0xC0, PUD +0xC8 */
#define GPG_PAGE         0x14000000U   /* GPG1_CON +0xA0, DAT +0xA4 */
#define HSI2C3_PAGE      0x12CD0000U
#define I2C0_GATE        (1u << 6)
#define HSI2C3_GATE      (1u << 13)

static volatile ULONG *MapPage (ULONG Phys)
{
  PHYSICAL_ADDRESS Pa; Pa.QuadPart = Phys;
  return (volatile ULONG *)MmMapIoSpace (Pa, 0x1000, MmNonCached);
}
#define R32(b, o)       ((b)[(o) / 4])
static VOID Delay (ULONG Us) { LARGE_INTEGER T; T.QuadPart = -(LONGLONG)Us * 10; KeDelayExecutionThread (KernelMode, FALSE, &T); }

static VOID Hsi2cInit (volatile ULONG *H, volatile ULONG *Cmu, volatile ULONG *Gpb)
{
  ULONG Filter, Temp0, Temp1, Temp2 = 0, Div, SclL;
  R32 (Cmu, 0x950) |= HSI2C3_GATE;
  R32 (Gpb, 0xA0) = (R32 (Gpb, 0xA0) & ~(0xFFu << 8)) | (0x33u << 8);
  R32 (Gpb, 0xA8) = (R32 (Gpb, 0xA8) & ~(0xFu << 4)) | (0xFu << 4);
  R32 (H, 0x00) |= (1u << 31); R32 (H, 0x00) &= ~(1u << 31);
  R32 (H, 0x40) |= (7u << 16);
  R32 (H, 0x00) = (1u << 0) | (1u << 3);
  R32 (H, 0x08) = 0xF;
  R32 (H, 0x20) = 0;
  Filter = (R32 (H, 0x40) >> 16) & 7;
  Temp0 = (66600000u / 400000u) - 8u - (2u * Filter);
  for (Div = 0; Div < 256u; Div++) { Temp1 = Temp0 / (Div + 1u); if (Temp1 < 128u) { Temp2 = Temp1 - 2u; break; } }
  SclL = Temp2 / 2u;
  R32 (H, 0x60) = (SclL << 24) | (SclL << 16) | (SclL << 8);
  R32 (H, 0x64) = ((SclL / 2u) << 24) | (SclL << 8) | SclL;
  R32 (H, 0x68) = (Div << 16) | Temp2;
  R32 (H, 0x6C) = SclL / 2u;
}
static BOOLEAN Hsi2cWrite (volatile ULONG *H, UCHAR Addr, UCHAR Reg, UCHAR Val)
{
  ULONG Ctl, Auto;
  R32 (H, 0x48) &= ~(1u << 31);
  R32 (H, 0x04) = (1u << 0) | (1u << 1) | (0x20u << 16) | (0x20u << 4);
  Ctl  = (R32 (H, 0x00) & ~((1u << 6) | (1u << 7))) | (1u << 7);
  Auto = (R32 (H, 0x44) & ~((1u << 16) | (1u << 17) | 0xFFFFu)) | (1u << 17) | 2u;
  R32 (H, 0x70) = ((ULONG)Addr & 0x7F) << 10;
  R32 (H, 0x00) = Ctl;
  R32 (H, 0x44) = Auto;
  R32 (H, 0x44) = Auto | (1u << 31);
  R32 (H, 0x34) = Reg;
  R32 (H, 0x34) = Val;
  for (ULONG W = 0; W < 50000u; W++) {
    if (R32 (H, 0x30) == 0x01000100u && R32 (H, 0x50) == 0) return TRUE;
    KeStallExecutionProcessor (1);
  }
  return FALSE;
}
static VOID TouchPowerSequence (PDEVICE_CONTEXT C)
{
  volatile ULONG *Cmu = MapPage (CMU_PERIC_PAGE), *Gpb = MapPage (GPB_PAGE), *Gpg = MapPage (GPG_PAGE), *H = MapPage (HSI2C3_PAGE);
  ULONG Res = 0;
  if (!Cmu || !Gpb || !Gpg || !H) { RegU (C, L"PowerSeq", 0xDEAD); goto Out; }
  /* etat AVANT (preuve de l'hypothese horloge / broches / reset) */
  RegU (C, L"PreClkGatePeric", R32 (Cmu, 0x950));
  RegU (C, L"PreGpb3Con", R32 (Gpb, 0xC0));
  RegU (C, L"PreGpg1Con", R32 (Gpg, 0xA0));
  RegU (C, L"PreGpg1Dat", R32 (Gpg, 0xA4));
  /* rails tsp_3.3v (LDO24) et tsp_1.8v (LDO32) */
  Hsi2cInit (H, Cmu, Gpb);
  if (Hsi2cWrite (H, 0x66, 0x54, 0xF2)) Res |= 1;
  if (Hsi2cWrite (H, 0x66, 0x5C, 0xD0)) Res |= 2;
  /* TSP_RST GPG1(1) en sortie, niveau haut */
  R32 (Gpg, 0xA0) = (R32 (Gpg, 0xA0) & ~(0xFu << 4)) | (0x1u << 4);
  R32 (Gpg, 0xA4) |= (1u << 1);
  /* horloge I2C0 + broches GPB3_0/1 en fonction 2, sans pull */
  R32 (Cmu, 0x950) |= I2C0_GATE;
  R32 (Gpb, 0xC0) = (R32 (Gpb, 0xC0) & ~0xFFu) | 0x22u;
  R32 (Gpb, 0xC8) &= ~0xFu;
  Delay (150000);                                   /* demarrage du s5707 */
  RegU (C, L"PowerSeq", Res | 0x100);              /* bit0 LDO24 ok, bit1 LDO32 ok */
  RegU (C, L"PostClkGatePeric", R32 (Cmu, 0x950));
  RegU (C, L"PostGpb3Con", R32 (Gpb, 0xC0));
Out:
  if (Cmu) MmUnmapIoSpace ((PVOID)Cmu, 0x1000);
  if (Gpb) MmUnmapIoSpace ((PVOID)Gpb, 0x1000);
  if (Gpg) MmUnmapIoSpace ((PVOID)Gpg, 0x1000);
  if (H)   MmUnmapIoSpace ((PVOID)H, 0x1000);
}


static NTSTATUS RmiWrite1 (PDEVICE_CONTEXT C, USHORT Addr, UCHAR V)
{
  UCHAR B[2]; NTSTATUS S = SetPage (C, (UCHAR)(Addr >> 8));
  if (!NT_SUCCESS (S)) return S;
  B[0] = (UCHAR)Addr; B[1] = V; return SpbWrite (C, B, 2);
}

/* PDT page 0 + configuration F01 (TouchDxe SynapticsRmi4Init). */
static NTSTATUS Rmi4Init (PDEVICE_CONTEXT C)
{
  UCHAR E[6], Q8[4], Clr[2], IntBit = 0; NTSTATUS S;
  C->CurPage = 0xFE;
  for (USHORT A = 0xE9; A >= 0x0A; A -= 6) {
    S = RmiRead (C, A, E, 6);
    if (!NT_SUCCESS (S)) return S;
    if (E[5] == 0 || E[5] == 0xFF) break;
    if (E[5] == 0x01) { C->F01Query = E[0]; C->F01Ctrl = E[2]; C->F01Data = E[3]; }
    if (E[5] == 0x12 && IntBit + (E[4] & 7) > 8) return STATUS_NOT_SUPPORTED;
    if (E[5] == 0x12) { C->F12Query = E[0]; C->F12Data = E[3]; C->F12Mask = (UCHAR)(((1u << (E[4] & 7)) - 1u) << IntBit); }
    IntBit = (UCHAR)(IntBit + (E[4] & 7));
  }
  if (C->F01Data == 0 || C->F12Data == 0) return STATUS_NOT_FOUND;
  RtlZeroMemory (Q8, sizeof (Q8));
  if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Query + 8), Q8, sizeof (Q8)))) C->F12Off = Q8[1] & 1;
  if (!C->F12Mask) return STATUS_NOT_SUPPORTED;
  S = RmiWrite1 (C, C->F01Ctrl, 0x80);
  if (NT_SUCCESS (S)) S = RmiWrite1 (C, (USHORT)(C->F01Ctrl + 1), C->F12Mask);
  if (NT_SUCCESS (S)) S = RmiRead (C, C->F01Data, Clr, sizeof (Clr));
  if (!NT_SUCCESS (S)) return S;
  RegU (C, L"F12Data", C->F12Data); RegU (C, L"F12Mask", C->F12Mask); RegU (C, L"F12Off", C->F12Off);
  OsLog ("rmi4hid: F01 d%02x c%02x F12 d%02x mask %02x off %u", C->F01Data, C->F01Ctrl, C->F12Data, C->F12Mask, C->F12Off);
  return STATUS_SUCCESS;
}

static VOID SendReport (PDEVICE_CONTEXT Ctx)
{
  HID_TOUCH_REPORT Report; WDFREQUEST Request; WDFMEMORY Memory; UCHAR Count = 0; NTSTATUS Status;
  RtlZeroMemory (&Report, sizeof (Report));
  Report.ReportId = REPORTID_TOUCH;
  for (ULONG i = 0; i < MAX_CONTACTS; i++) {
    FINGER_STATE *F = &Ctx->Fingers[i];
    if (!F->Down && !F->Active) continue;
    Report.Contacts[Count].Tip = F->Down ? 1 : 0;
    Report.Contacts[Count].ContactId = (UCHAR)i;
    Report.Contacts[Count].X = F->X;
    Report.Contacts[Count].Y = F->Y;
    Count++;
  }
  if (Count == 0) return;
  Report.ContactCount = Count;
  WdfSpinLockAcquire (Ctx->Lock);
  Status = WdfIoQueueRetrieveNextRequest (Ctx->ReportQueue, &Request);
  WdfSpinLockRelease (Ctx->Lock);
  if (!NT_SUCCESS (Status)) { if ((Ctx->Dropped++ % 100) == 0) OsLog ("rmi4hid: %lu rapports sans lecteur", Ctx->Dropped); return; }
  if ((Ctx->Delivered++ % 50) == 0) OsLog ("rmi4hid: %lu rapports, %u contacts, (%u,%u)", Ctx->Delivered, Count, Report.Contacts[0].X, Report.Contacts[0].Y);
  if (NT_SUCCESS (WdfRequestRetrieveOutputMemory (Request, &Memory)) &&
      NT_SUCCESS (WdfMemoryCopyFromBuffer (Memory, 0, &Report, sizeof (Report))))
  {
    for (ULONG i = 0; i < MAX_CONTACTS; i++) Ctx->Fingers[i].Active = Ctx->Fingers[i].Down;
    WdfRequestCompleteWithInformation (Request, STATUS_SUCCESS, sizeof (Report));
  }
  else
    WdfRequestComplete (Request, STATUS_BUFFER_TOO_SMALL);
}

BOOLEAN EvtIsr (WDFINTERRUPT Interrupt, ULONG MessageId)
{
  PDEVICE_CONTEXT C = GetCtx (WdfInterruptGetDevice (Interrupt));
  UCHAR St[2] = { 0xEE, 0xEE }, Buf[MAX_CONTACTS * F12_RECORD];
  UNREFERENCED_PARAMETER (MessageId);
  NTSTATUS S;
  C->Irqs++;
  /* v05 : garde anti-tempete. Une ligne de niveau qui reste basse sans donnees
     tactiles ne doit jamais monopoliser l'unique coeur : au-dela de 20 IRQ
     inutiles d'affilee, on dort 20 ms par IRQ (50 Hz max), et on le journalise. */
  if (!C->Ready) { S = STATUS_DEVICE_NOT_READY; St[0] = St[1] = 0xEE; goto Useless; }
  S = RmiRead (C, C->F01Data, St, 2);
  if (C->Irqs <= 5 || (C->Irqs % 500) == 0)
    OsLog ("rmi4hid: IRQ %lu st 0x%08lx f01 %02x %02x inutiles %lu freins %lu rapports %lu",
           C->Irqs, S, NT_SUCCESS (S) ? St[0] : 0xEE, NT_SUCCESS (S) ? St[1] : 0xEE, C->Useless, C->Throttled, C->Delivered);
  if (!NT_SUCCESS (S)) goto Useless;
  if (St[0] & 0x80) {
    OsLog ("rmi4hid: reset/config perdue (f01 %02x), reconfiguration", St[0]);
    if (!NT_SUCCESS (RmiWrite1 (C, C->F01Ctrl, 0x80))) goto Useless;
    if (!NT_SUCCESS (RmiWrite1 (C, (USHORT)(C->F01Ctrl + 1), C->F12Mask))) goto Useless;
  }
  if ((St[1] & C->F12Mask) == 0) goto Useless;
  if (!NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Data + C->F12Off), Buf, sizeof (Buf)))) goto Useless;
  C->Useless = 0;
  for (ULONG i = 0; i < MAX_CONTACTS; i++) {
    PUCHAR R = &Buf[i * F12_RECORD];
    USHORT X = (USHORT)(R[1] | (R[2] << 8)), Y = (USHORT)(R[3] | (R[4] << 8));
    BOOLEAN Down = ((R[0] & 7) != 0) && !(X == 0xFFFF && Y == 0xFFFF);
    if (Down) {
      C->Fingers[i].X = X > TOUCH_MAX_X ? TOUCH_MAX_X : X;
      C->Fingers[i].Y = Y > TOUCH_MAX_Y ? TOUCH_MAX_Y : Y;
    }
    C->Fingers[i].Down = Down;
  }
  SendReport (C);
  return TRUE;
Useless:
  if (++C->Useless > 20) {
    if ((C->Throttled++ % 250) == 0)
      OsLog ("rmi4hid: tempete IRQ (%lu inutiles, st 0x%08lx f01 %02x %02x), frein 20 ms", C->Useless, S, St[0], St[1]);
    Delay (20000);
  }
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
  PDEVICE_CONTEXT Ctx = GetCtx (WdfIoQueueGetDevice (Queue));
  HID_DEVICE_ATTRIBUTES A; HID_MAXCOUNT_REPORT M; NTSTATUS Status;
  if (Ctx->Ioctls < 30) { Ctx->Ioctls++; OsLog ("rmi4hid: ioctl 0x%08lx (in %Iu, out %Iu)", Code, In, Out); }
  switch (Code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: Status = CopyToOutput (Request, &mHidDescriptor, sizeof (mHidDescriptor)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: Status = CopyToOutput (Request, mReportDescriptor, sizeof (mReportDescriptor)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
      RtlZeroMemory (&A, sizeof (A)); A.Size = sizeof (A); A.VendorID = 0x06CB; A.ProductID = 0x5707; A.VersionNumber = 0x0100;
      Status = CopyToOutput (Request, &A, sizeof (A)); break;
    case IOCTL_HID_READ_REPORT:
      WdfSpinLockAcquire (Ctx->Lock);
      Status = WdfRequestForwardToIoQueue (Request, Ctx->ReportQueue);
      WdfSpinLockRelease (Ctx->Lock);
      if (NT_SUCCESS (Status)) return;
      break;
    case IOCTL_HID_GET_FEATURE:
      M.ReportId = REPORTID_MAXCOUNT; M.MaxCount = MAX_CONTACTS;
      Status = CopyToOutput (Request, &M, sizeof (M)); break;
    case IOCTL_HID_SET_FEATURE: case IOCTL_HID_ACTIVATE_DEVICE: case IOCTL_HID_DEACTIVATE_DEVICE:
      Status = STATUS_SUCCESS; break;
    default: Status = STATUS_NOT_SUPPORTED; break;
  }
  WdfRequestComplete (Request, Status);
}

NTSTATUS EvtPrepareHardware (WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device); ULONG Count = WdfCmResourceListGetCount (Trans); BOOLEAN Found = FALSE;
  WDF_IO_TARGET_OPEN_PARAMS Open; NTSTATUS S;
  DECLARE_UNICODE_STRING_SIZE (Path, RESOURCE_HUB_PATH_SIZE);
  UNREFERENCED_PARAMETER (Raw);
  if (!NT_SUCCESS (WdfDeviceOpenRegistryKey (Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &C->Key))) C->Key = NULL;
  for (ULONG i = 0; i < Count; i++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR D = WdfCmResourceListGetDescriptor (Trans, i);
    if (D->Type == CmResourceTypeConnection && D->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
        D->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C && !Found) {
      C->Connection.LowPart = D->u.Connection.IdLowPart; C->Connection.HighPart = D->u.Connection.IdHighPart; Found = TRUE;
    }
  }
  if (!Found) { OsLog ("rmi4hid: pas de connexion I2C"); RegU (C, L"Step", 2); return STATUS_NOT_FOUND; }
  if (C->Spb == NULL) {
    S = RESOURCE_HUB_CREATE_PATH_FROM_ID (&Path, C->Connection.LowPart, C->Connection.HighPart);
    if (NT_SUCCESS (S)) S = WdfIoTargetCreate (Device, WDF_NO_OBJECT_ATTRIBUTES, &C->Spb);
    if (NT_SUCCESS (S)) { WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME (&Open, &Path, GENERIC_READ | GENERIC_WRITE); S = WdfIoTargetOpen (C->Spb, &Open); }
    if (!NT_SUCCESS (S)) { OsLog ("rmi4hid: ouverture SPB 0x%08lx", S); RegU (C, L"Step", 3); return S; }
  }
  C->Opened = TRUE;
  return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_ENTRY TouchEntry;
static NTSTATUS TouchEntry (WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  NTSTATUS S;
  UNREFERENCED_PARAMETER (Previous);
  C->Ready = FALSE;
  C->F01Data = C->F12Data = C->F12Mask = C->F12Off = 0;
  RtlZeroMemory (C->Fingers, sizeof (C->Fingers));
  TouchPowerSequence (C);
  S = Rmi4Init (C);
  RegU (C, L"Step", NT_SUCCESS (S) ? 7 : 4); RegU (C, L"LastStatus", (ULONG)S);
  if (!NT_SUCCESS (S)) { OsLog ("rmi4hid: init RMI4 0x%08lx", S); return S; }
  C->Ready = TRUE;
  OsLog ("rmi4hid: pret (1600x2560, %u contacts)", MAX_CONTACTS);
  return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_EXIT TouchExit;
static NTSTATUS TouchExit (WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Target);
  C->Ready = FALSE; // IRQ disconnected. No synchronous I2C during shutdown.
  OsLog ("rmi4hid: D0 exit IRQ %lu delivered %lu dropped %lu", C->Irqs, C->Delivered, C->Dropped);
  return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE ReleaseTouch;
static NTSTATUS ReleaseTouch (WDFDEVICE Device, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  UNREFERENCED_PARAMETER (Trans);
  // Interrupts disconnected by KMDF. Also handles partial Prepare failures.
  if (C->Spb) {
    if (C->Opened) WdfIoTargetClose (C->Spb);
    WdfObjectDelete (C->Spb);
    C->Spb = NULL;
    C->Opened = FALSE;
  }
  if (C->Key) { WdfRegistryClose (C->Key); C->Key = NULL; }
  return STATUS_SUCCESS;
}

NTSTATUS EvtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS Pnp; WDF_OBJECT_ATTRIBUTES A; WDF_IO_QUEUE_CONFIG Q; WDF_INTERRUPT_CONFIG Ic;
  WDFDEVICE Dev; WDFQUEUE Queue; PDEVICE_CONTEXT C; NTSTATUS S;
  UNREFERENCED_PARAMETER (Driver);
  WdfFdoInitSetFilter (Init);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp); Pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
  Pnp.EvtDeviceD0Entry = TouchEntry;
  Pnp.EvtDeviceD0Exit = TouchExit;
  Pnp.EvtDeviceReleaseHardware = ReleaseTouch;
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
  WDF_INTERRUPT_CONFIG_INIT (&Ic, EvtIsr, NULL); Ic.PassiveHandling = TRUE;
  return WdfInterruptCreate (Dev, &Ic, WDF_NO_OBJECT_ATTRIBUTES, &C->Interrupt);
}

NTSTATUS DriverEntry (PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
  WDF_DRIVER_CONFIG Cfg;
  OsLogInit (); OsLog ("rmi4hid: DriverEntry");
  WDF_DRIVER_CONFIG_INIT (&Cfg, EvtDeviceAdd);
  return WdfDriverCreate (Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
}
