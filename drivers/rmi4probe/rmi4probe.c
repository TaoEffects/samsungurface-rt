/** @file
  rmi4probe : sonde du controleur tactile Synaptics RMI4 (SM-T700, I2C0 0x20,
  ACPI\EXYN5020) pour Windows RT 8.1 (KMDF 1.13). Samsungurface, Claude,
  10/12/2026. Ne gere PAS encore le toucher : il valide le bus I2C
  (exynosi2c), l'alimentation de la puce et la ligne d'interruption GPIO
  (exynosgpio), et ecrit tout dans le registre du peripherique :
    HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\EXYN5020\0\Device Parameters
  Valeurs : PowerSeq, Pre.. et Post.. (horloge, broches, reset), Step, LastStatus, Resources, Pdt (texte), F01Query, F01Status,
  IrqCount, IrqLastStatus, IrqState.
  RMI4 sur I2C : registre 0xFF = selection de page ; table PDT a partir de
  0xE9 en descendant, entrees de 6 octets (query, command, control, data,
  nb sources IT | version, numero de fonction).
  Securite : l'interruption n'est creee qu'apres une lecture I2C reussie de
  F01 ; au-dela de IRQ_STORM interruptions dont la lecture echoue, elle est
  desactivee (work item) pour ne pas figer WinRE.
  Base : structure SPB/GPIO du mxt1664s de J0SH1X (domaine public).
**/
#include <ntddk.h>
#include <wdf.h>
#include <spb.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <ntstrsafe.h>
#include "oslog.h"

#define IRQ_STORM 2000

typedef struct {
  WDFIOTARGET   Spb;
  WDFKEY        Key;
  WDFINTERRUPT  Interrupt;
  WDFWORKITEM   DisableItem;
  LARGE_INTEGER Connection;
  UCHAR         CurPage;
  USHORT        F01Data;      // adresse complete (page << 8 | offset)
  BOOLEAN       HaveF01;
  ULONG         IrqCount;
  ULONG         IrqFails;
  BOOLEAN       IrqDisabled;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (DEVICE_CONTEXT, GetCtx)

DRIVER_INITIALIZE               DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD       EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_INTERRUPT_ISR           EvtIsr;
EVT_WDF_WORKITEM                EvtDisableWork;

static VOID RegU (PDEVICE_CONTEXT C, PCWSTR Name, ULONG V)
{
  UNICODE_STRING N;
  if (C->Key == NULL) return;
  RtlInitUnicodeString (&N, Name);
  WdfRegistryAssignULong (C->Key, &N, V);
}
static VOID RegS (PDEVICE_CONTEXT C, PCWSTR Name, PCWSTR S)
{
  UNICODE_STRING N; size_t L = 0;
  if (C->Key == NULL) return;
  RtlInitUnicodeString (&N, Name);
  RtlStringCchLengthW (S, 1024, &L);
  WdfRegistryAssignValue (C->Key, &N, REG_SZ, (ULONG)((L + 1) * sizeof (WCHAR)), (PVOID)S);
}
static NTSTATUS Step (PDEVICE_CONTEXT C, ULONG S, NTSTATUS St)
{
  RegU (C, L"Step", S); RegU (C, L"LastStatus", (ULONG)St);
  OsLog ("rmi4probe: step %lu status 0x%08lx", S, St);
  return St;
}

static NTSTATUS SpbWrite (PDEVICE_CONTEXT C, PUCHAR Buf, ULONG Len)
{
  WDF_MEMORY_DESCRIPTOR In; ULONG_PTR Bytes;
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&In, Buf, Len);
  return WdfIoTargetSendWriteSynchronously (C->Spb, NULL, &In, NULL, NULL, &Bytes);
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
  WDF_MEMORY_DESCRIPTOR In; ULONG_PTR Bytes;
  S = SetPage (C, (UCHAR)(Addr >> 8));
  if (!NT_SUCCESS (S)) return S;
  R = (UCHAR)Addr;
  SPB_TRANSFER_LIST_INIT (&Seq.List, 2);
  Seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionToDevice, 0, &R, 1);
  Seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionFromDevice, 0, Buf, Len);
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&In, &Seq, sizeof (Seq));
  return WdfIoTargetSendIoctlSynchronously (C->Spb, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &In, NULL, NULL, &Bytes);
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

static NTSTATUS Probe (PDEVICE_CONTEXT C)
{
  WCHAR Pdt[512]; size_t Rem; PWSTR P; UCHAR E[6]; NTSTATUS S = STATUS_SUCCESS;
  USHORT F01Query = 0; ULONG Found = 0;
  Pdt[0] = 0; P = Pdt; Rem = 512;
  C->CurPage = 0xFE;                       // force la 1re selection de page
  for (UCHAR Page = 0; Page < 4; Page++) {
    for (USHORT A = 0xE9; A >= 0x0A; A -= 6) {
      S = RmiRead (C, (USHORT)((Page << 8) | A), E, 6);
      if (!NT_SUCCESS (S)) {
        RtlStringCchPrintfExW (P, Rem, &P, &Rem, 0, L"[p%u %02x ERR %08lx] ", Page, A, S);
        RegS (C, L"Pdt", Pdt);
        return S;
      }
      if (E[5] == 0 || E[5] == 0xFF) break;   // fin de la page
      Found++;
      RtlStringCchPrintfExW (P, Rem, &P, &Rem, 0, L"F%02X@p%u q%02x c%02x k%02x d%02x i%u v%u; ",
                             E[5], Page, E[0], E[1], E[2], E[3], E[4] & 7, (E[4] >> 5) & 3);
      if (E[5] == 0x01) {
        C->F01Data = (USHORT)((Page << 8) | E[3]);
        F01Query   = (USHORT)((Page << 8) | E[0]);
        C->HaveF01 = TRUE;
      }
    }
  }
  RegS (C, L"Pdt", Pdt);
  RegU (C, L"PdtCount", Found);
  if (!C->HaveF01) return STATUS_NOT_FOUND;
  {
    UCHAR Q[21]; WCHAR T[128]; UCHAR D[2] = { 0, 0 };
    RtlZeroMemory (Q, sizeof (Q));
    S = RmiRead (C, F01Query, Q, 21);       // manufacturer, props, ..., product ID (11..20)
    if (NT_SUCCESS (S)) {
      CHAR Id[11]; for (int i = 0; i < 10; i++) Id[i] = (Q[11 + i] >= 0x20 && Q[11 + i] < 0x7F) ? (CHAR)Q[11 + i] : '.';
      Id[10] = 0;
      RtlStringCchPrintfW (T, 128, L"manuf=%02x props=%02x id=%S", Q[0], Q[1], Id);
      RegS (C, L"F01Query", T);
    }
    S = RmiRead (C, C->F01Data, D, 2);       // statut appareil, statut IT (lu = acquitte)
    RegU (C, L"F01Status", (ULONG)D[0] | ((ULONG)D[1] << 8));
  }
  return S;
}

BOOLEAN EvtIsr (WDFINTERRUPT Interrupt, ULONG MessageId)
{
  PDEVICE_CONTEXT C = GetCtx (WdfInterruptGetDevice (Interrupt));
  UCHAR D[2] = { 0, 0 }; NTSTATUS S;
  UNREFERENCED_PARAMETER (MessageId);
  C->IrqCount++;
  if (C->IrqDisabled) return TRUE;
  S = RmiRead (C, C->F01Data, D, 2);           // lit = acquitte, la ligne remonte
  if (!NT_SUCCESS (S)) {
    C->IrqFails++;
    if (C->IrqFails >= IRQ_STORM && !C->IrqDisabled) {
      C->IrqDisabled = TRUE;
      WdfWorkItemEnqueue (C->DisableItem);
    }
  }
  if ((C->IrqCount & 0xF) == 1 || !NT_SUCCESS (S)) {   // limite les ecritures registre
    RegU (C, L"IrqCount", C->IrqCount);
    RegU (C, L"IrqLastStatus", (ULONG)S);
    RegU (C, L"IrqIntStatus", D[1]);
  }
  return TRUE;
}

VOID EvtDisableWork (WDFWORKITEM Item)
{
  PDEVICE_CONTEXT C = GetCtx (WdfWorkItemGetParentObject (Item));
  WdfInterruptDisable (C->Interrupt);
  RegS (C, L"IrqState", L"DESACTIVEE (tempete : lectures I2C en echec)");
}

NTSTATUS EvtPrepareHardware (WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
  PDEVICE_CONTEXT C = GetCtx (Device);
  ULONG Count = WdfCmResourceListGetCount (Trans), Gsi = 0; BOOLEAN Found = FALSE;
  PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc; NTSTATUS S; WDF_IO_TARGET_OPEN_PARAMS Open;
  DECLARE_UNICODE_STRING_SIZE (Path, RESOURCE_HUB_PATH_SIZE);

  S = WdfDeviceOpenRegistryKey (Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &C->Key);
  if (!NT_SUCCESS (S)) C->Key = NULL;
  RegS (C, L"IrqState", L"non creee");
  RegU (C, L"IrqCount", 0);
  Step (C, 1, STATUS_SUCCESS);                 // 1 = PrepareHardware atteint

  for (ULONG i = 0; i < Count; i++) {
    Desc = WdfCmResourceListGetDescriptor (Trans, i);
    if (Desc->Type == CmResourceTypeConnection && Desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
        Desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C && !Found) {
      C->Connection.LowPart = Desc->u.Connection.IdLowPart;
      C->Connection.HighPart = Desc->u.Connection.IdHighPart;
      Found = TRUE;
    } else if (Desc->Type == CmResourceTypeInterrupt) {
      Gsi = WdfCmResourceListGetDescriptor (Raw, i)->u.Interrupt.Vector;
    }
  }
  RegU (C, L"Resources", Count | (Found ? 0x100 : 0));
  RegU (C, L"Gsi", Gsi);
  if (!Found) return Step (C, 2, STATUS_NOT_FOUND);       // 2 = pas de connexion I2C

  S = RESOURCE_HUB_CREATE_PATH_FROM_ID (&Path, C->Connection.LowPart, C->Connection.HighPart);
  if (NT_SUCCESS (S)) S = WdfIoTargetCreate (Device, WDF_NO_OBJECT_ATTRIBUTES, &C->Spb);
  if (NT_SUCCESS (S)) {
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME (&Open, &Path, GENERIC_READ | GENERIC_WRITE);
    S = WdfIoTargetOpen (C->Spb, &Open);
  }
  if (!NT_SUCCESS (S)) return Step (C, 3, S);             // 3 = ouverture SPB echouee

  TouchPowerSequence (C);                               /* sans flash : ce que faisait TouchDxe */
  S = Probe (C);
  if (!NT_SUCCESS (S)) {
    Step (C, 4, S);                                       // 4 = lecture RMI4 echouee
    return STATUS_SUCCESS;                                // le peripherique reste demarre pour le diag
  }
  Step (C, 5, S);                                         // 5 = PDT + F01 lus

  {
    WDF_INTERRUPT_CONFIG Ic; WDF_WORKITEM_CONFIG Wc; WDF_OBJECT_ATTRIBUTES A;
    WDF_WORKITEM_CONFIG_INIT (&Wc, EvtDisableWork);
    WDF_OBJECT_ATTRIBUTES_INIT (&A); A.ParentObject = Device;
    S = WdfWorkItemCreate (&Wc, &A, &C->DisableItem);
    if (NT_SUCCESS (S)) {
      WDF_INTERRUPT_CONFIG_INIT (&Ic, EvtIsr, NULL);
      Ic.PassiveHandling = TRUE;
      Ic.InterruptRaw = WdfCmResourceListGetDescriptor (Raw, 0);
      Ic.InterruptTranslated = NULL;
      for (ULONG i = 0; i < Count; i++) {
        if (WdfCmResourceListGetDescriptor (Trans, i)->Type == CmResourceTypeInterrupt) {
          Ic.InterruptRaw = WdfCmResourceListGetDescriptor (Raw, i);
          Ic.InterruptTranslated = WdfCmResourceListGetDescriptor (Trans, i);
        }
      }
      S = (Ic.InterruptTranslated != NULL) ? WdfInterruptCreate (Device, &Ic, WDF_NO_OBJECT_ATTRIBUTES, &C->Interrupt)
                                           : STATUS_NOT_FOUND;
    }
    RegS (C, L"IrqState", NT_SUCCESS (S) ? L"creee" : L"creation echouee");
    if (!NT_SUCCESS (S)) Step (C, 6, S);                  // 6 = interruption non creee
    else Step (C, 7, S);                                  // 7 = tout est en place
  }
  return STATUS_SUCCESS;
}

NTSTATUS EvtDeviceAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS Pnp; WDF_OBJECT_ATTRIBUTES A; WDFDEVICE Dev;
  UNREFERENCED_PARAMETER (Driver);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&A, DEVICE_CONTEXT);
  return WdfDeviceCreate (&Init, &A, &Dev);
}

NTSTATUS DriverEntry (PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
  WDF_DRIVER_CONFIG Cfg;
  OsLogInit ();
  OsLog ("rmi4probe: DriverEntry");
  WDF_DRIVER_CONFIG_INIT (&Cfg, EvtDeviceAdd);
  return WdfDriverCreate (Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
}
