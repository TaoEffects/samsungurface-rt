/** @file
  DiagSeq.c — v1 : séquence diagnostique autonome numérotée (build 020-min).

  Contexte (tao, session 8, STOP) : le symptôme est l'instabilité ALEATOIRE de
  l'interaction dashboard (freeze complet ou « not found » sur n'importe quel
  bouton, indépendamment de l'entrée, depuis plusieurs builds). Cette
  variante remplace TOUTE interface par une séquence AUTOMATIQUE exécutée
  dès le démarrage (PcdBootManagerMenuFile -> DiagSeq), sans aucune
  intervention physique :

    - PAS de dashboard, PAS d'animations, PAS de callbacks superflus
    - composants suspects RETIRES du build (SdLogDxe, UsbFn/UsbLog, TouchDxe,
      CpuFreqDxe, SmbiosPlatform, HII/SetupBrowser/Shell/UiApp)
    - chaque étape : marqueur "STEP NN START" AVANT, résultat + "DONE" APRÈS
    - WATCHDOG (20 s) ré-armé à chaque étape : une étape qui gèle => reset
      automatique => la séquence redémarre et re-gèle à la MÊME étape =>
      localisation reproductible par simple lecture d'écran
    - lecture seule stricte : aucune écriture disque, aucun LoadImage tiers
    - attentes bornées partout (aucune boucle infinie d'attente)

  Sortie : Print() sur ConOut (GraphicsConsole -> framebuffer), lisible
  directement ; chaque étape reste visible (défilement).

  Étapes :
    00  bannière + identité firmware (confirme le build 020-min)
    01  GOP (mode/résolution/framebuffer) — lecture seule
    02  CPACR (état VFP/NEON)
    03  GPIO bruts (GPX0DAT, GPX2DAT) + détection carte
    04  registres dw_mmc.2 (CDETECT, STATUS, RINTSTS, CTRL, CTYPE, BLKSIZ, FIFOCNT)
    05  énumération BlockIo (compte + classification, AUCUN I/O)
    06  lecture LBA0 eMMC (chemin prouvé) + signature
    07  handles SD (amovibles/logiques) -> liste
    08  lecture LBA0 SD (premier I/O microSD réel) + signature MBR/part type
    09  énumération SFS + OpenVolume + 6 entrées de racine par volume
    10  fichiers cibles (bootarm/BCD/boot.sdi/boot.wim) open-only + tailles
    11  carte mémoire : libre + contigu max <2G/<4G
    12  keypad : poll ReadKeyStroke 8 s (compteur, optionnel)
    13  SÉQUENCE TERMINÉE (base)
    14  PREVLOG : journal persistant 0x9E000000 du run precedent + preuve de persistance
    15  FIMD/DSI : états FIMD1/DSIM0 avant lancement (lecture passive)
    16  LAUNCH : lancement contrôlé \EFI\Microsoft\Boot\bootarm.efi, watchdog 180 s,
        puis veille infinie ; le heartbeat 1 Hz raconte le run au boot suivant
*/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/IoLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextIn.h>
#include <Guid/FileInfo.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>
#include "../../Include/DiagJournal.h"

#define DIAGSEQ_VERSION  L"v5A (sondes PPI27/CP14/FB, MADT mono)"
#define WATCHDOG_SECONDS 20

/* ---- lectures timer generique ARM (GO P0) : LECTURES SEULES ---- */
STATIC
UINT32
ReadCntfrq (
  VOID
  )
{
  UINT32  V;
  __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (V));
  return V;
}

STATIC
UINT32
ReadCntkctl (
  VOID
  )
{
  UINT32  V;
  __asm__ volatile ("mrc p15, 0, %0, c14, c1, 0" : "=r" (V));
  return V;
}

STATIC
UINT32
ReadMpidr (
  VOID
  )
{
  UINT32  V;
  __asm__ volatile ("mrc p15, 0, %0, c0, c0, 5" : "=r" (V));
  return V;
}

/* CNTPCT : double lecture coherente (hi/lo/hi) */
STATIC
UINT64
ReadCntpct (
  VOID
  )
{
  UINT32  Lo, Hi, Hi2;
  /* MRRC : le PREMIER registre est le mot BAS, le second le mot HAUT
     (bug P0 : ordre inverse -> delta affiche = (delta mot bas) << 32) */
  do {
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r" (Lo), "=r" (Hi));
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r" (Lo), "=r" (Hi2));
  } while (Hi != Hi2);
  return ((UINT64)Hi << 32) | Lo;
}

/* protocole snapshot journal (export microSD, GO v4g) */
STATIC EFI_GUID  gEfiDiagJournalSnapshotProtocolGuid = EFI_DIAG_JOURNAL_SNAPSHOT_PROTOCOL_GUID;

/* ---------- sortie : écran uniquement, jamais bloquante ---------- */

STATIC
VOID
StepStart (
  IN CONST CHAR16 *Label
  )
{
  /* watchdog ré-armé AVANT chaque étape : gel => reset => même étape */
  gBS->SetWatchdogTimer (WATCHDOG_SECONDS, 0x10000, 0, NULL);
  {
    /* journalisation : le run suivant saura ou le gel s'est produit */
    EFI_TPL  Tpl;
    UINT32   StepNum = 0;

    if ((Label[0] == L'S') && (Label[1] == L'T') &&
        (Label[5] >= L'0') && (Label[5] <= L'9') &&
        (Label[6] >= L'0') && (Label[6] <= L'9'))
    {
      StepNum = (UINT32)(Label[5] - L'0') * 10u + (UINT32)(Label[6] - L'0');
    }

    Tpl = gBS->RaiseTPL (TPL_CALLBACK);
    DjWrite (DJ_T_STEP, StepNum, 0);
    gBS->RestoreTPL (Tpl);
  }
  Print (L"\n== %s START ==\n", Label);
}

STATIC
VOID
StepDone (
  IN CONST CHAR16 *Label
  )
{
  Print (L"== %s DONE ==\n", Label);
  gBS->Stall (250000);  /* 250 ms : laisse le temps de lire la progression */
}

/* ---------------- v5 : journalisation protegee + sonde CP14 sous garde ---------------- */

STATIC
VOID
DjLogV5 (
  IN UINT32  Type,
  IN UINT32  Arg,
  IN UINT64  Data
  )
{
  EFI_TPL  Tpl = gBS->RaiseTPL (TPL_CALLBACK);

  DjWriteCrit (Type, Arg, Data);
  gBS->RestoreTPL (Tpl);
}

/* Sonde CP14 (arbitrage ChatGPT H2 + exigences Claude 13/12) :
   - LECTURES SEULES, aucune ecriture (registres d'autorisation intouchables) ;
   - chaque acces PRE-MARQUE dans le journal AVANT execution : un hang materiel
     laisse le dernier acces tente comme derniere trace (le gestionnaire
     d'exception ne protege PAS du hang) ;
   - garde d'exception : VBAR temporaire (table ARM, alignee 32) ; chaque
     lecture gardee a la forme exacte :
         movs r2,#0 ; mrc(A) ; b 90f ; nop ; movs r2,#1 ; 90:
     undef/prefetch sur l'mrc -> LR=A+4, handler +4 -> atterrit sur le
     marqueur (r2=1) ; data abort -> LR=A+8 -> atterrit sur le marqueur.
     Resultat par registre : r2=0 lecture OK, r2=1 exception.
   - issue 3 (valeur incoherente) jugee par l'analyse : valeur brute journalisee.
   Registres testes (lectures, 14, map Claude B1) : DBGDIDR, DSCRint, DSCRext,
   OSLSR, OSDLR, PRCR, PRSR, DBGCLAIMSET, DBGCLAIMCLR, DBGAUTHSTATUS,
   BVR0, BCR0, WVR0, WCR0. */

__attribute__((aligned(32)))
__attribute__((naked, target("arm")))
STATIC
VOID
V5Cp14Vectors (
  VOID
  )
{
  __asm__ volatile (
    "b   7f \n"                 /* 0x00 reset : jamais pris */
    "b   1f \n"                 /* 0x04 Undef */
    "b   6f \n"                 /* 0x08 SVC : jamais pris (passage simple) */
    "b   2f \n"                 /* 0x0C Prefetch */
    "b   3f \n"                 /* 0x10 Data abort */
    "nop \n"                    /* 0x14 reserve */
    "subs pc, lr, #4 \n"        /* 0x18 IRQ : masque pendant la fenetre */
    "subs pc, lr, #4 \n"        /* 0x1C FIQ : masque pendant la fenetre */
  "1: \n"                       /* Undef : LR=PC+4 -> reprise a LR+4 (AUCUN registre general touche, B2) */
    "  add lr, lr, #4 \n"
    "  movs pc, lr \n"
  "2: \n"                       /* Prefetch : LR=PC+4 -> reprise a LR+4 */
    "  add lr, lr, #4 \n"
    "  movs pc, lr \n"
  "3: \n"                       /* Data : LR=PC+8 -> reprise native (atterrissage marqueur) */
    "  movs pc, lr \n"
  "6: \n"
    "  movs pc, lr \n"
  "7: \n"
    "  movs pc, lr \n"
  );
}

/* r0 = Res (valeurs @ idx*4, idx 0..13 ; flags @ 64+idx*4), r1 = index 0..13.
   B5 relecture : le dispatch de l'index 0 est OBLIGATOIRE (cmp r1,#0 ; bne 41f)
   juste apres le push, sinon TOUT index lit DBGDIDR et retourne.
   Labels UNIQUES (exigence relecture) : dispatch = 41..54 (41 = test index 1,
   ..., 53 = test index 13, 54 = index invalide) ; marqueurs de stockage =
   90..99 (blocs 0..9) et 80..83 (blocs 10..13). Les deux espaces ne se
   chevauchent jamais : chaque "b XXf" (marqueur) et "bne XXf" (dispatch)
   ne peut binder qu'une seule cible.
   B1 : registres CP14 REELS (mrc p14, opc1=0), map ARMv7 :
   DIDR c0c0-0, DSCRint c0c1-0, DSCRext c0c2-2, OSLSR c1c1-4, OSDLR c1c3-4,
   PRCR c1c4-4, PRSR c1c5-4, CLAIMSET c7c8-6, CLAIMCLR c7c9-6, AUTHSTATUS c7c14-6,
   BVR0 c0c0-4, BCR0 c0c0-5, WVR0 c0c0-6, WCR0 c0c0-7. */
__attribute__((naked))
STATIC
VOID
V5Cp14ProbeAsm (
  IN UINT32  *Res,
  IN UINT32   Index
  )
{
  __asm__ volatile (
    "push {r4, lr} \n"
    "cmp r1, #0 \n"  "bne 41f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c0, 0 \n"  "b 90f \n"  "nop \n"  "movs r2, #1 \n"
    "90: \n"  "str r3, [r0, #0] \n"  "str r2, [r0, #64] \n"  "pop {r4, pc} \n"
    "41: cmp r1, #1 \n"  "bne 42f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c1, 0 \n"  "b 91f \n"  "nop \n"  "movs r2, #1 \n"
    "91: \n"  "str r3, [r0, #4] \n"  "str r2, [r0, #68] \n"  "pop {r4, pc} \n"
    "42: cmp r1, #2 \n"  "bne 43f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c2, 2 \n"  "b 92f \n"  "nop \n"  "movs r2, #1 \n"
    "92: \n"  "str r3, [r0, #8] \n"  "str r2, [r0, #72] \n"  "pop {r4, pc} \n"
    "43: cmp r1, #3 \n"  "bne 44f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c1, c1, 4 \n"  "b 93f \n"  "nop \n"  "movs r2, #1 \n"
    "93: \n"  "str r3, [r0, #12] \n"  "str r2, [r0, #76] \n"  "pop {r4, pc} \n"
    "44: cmp r1, #4 \n"  "bne 45f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c1, c3, 4 \n"  "b 94f \n"  "nop \n"  "movs r2, #1 \n"
    "94: \n"  "str r3, [r0, #16] \n"  "str r2, [r0, #80] \n"  "pop {r4, pc} \n"
    "45: cmp r1, #5 \n"  "bne 46f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c1, c4, 4 \n"  "b 95f \n"  "nop \n"  "movs r2, #1 \n"
    "95: \n"  "str r3, [r0, #20] \n"  "str r2, [r0, #84] \n"  "pop {r4, pc} \n"
    "46: cmp r1, #6 \n"  "bne 47f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c1, c5, 4 \n"  "b 96f \n"  "nop \n"  "movs r2, #1 \n"
    "96: \n"  "str r3, [r0, #24] \n"  "str r2, [r0, #88] \n"  "pop {r4, pc} \n"
    "47: cmp r1, #7 \n"  "bne 48f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c7, c8, 6 \n"  "b 97f \n"  "nop \n"  "movs r2, #1 \n"
    "97: \n"  "str r3, [r0, #28] \n"  "str r2, [r0, #92] \n"  "pop {r4, pc} \n"
    "48: cmp r1, #8 \n"  "bne 49f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c7, c9, 6 \n"  "b 98f \n"  "nop \n"  "movs r2, #1 \n"
    "98: \n"  "str r3, [r0, #32] \n"  "str r2, [r0, #96] \n"  "pop {r4, pc} \n"
    "49: cmp r1, #9 \n"  "bne 50f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c7, c14, 6 \n"  "b 99f \n"  "nop \n"  "movs r2, #1 \n"
    "99: \n"  "str r3, [r0, #36] \n"  "str r2, [r0, #100] \n"  "pop {r4, pc} \n"
    "50: cmp r1, #10 \n"  "bne 51f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c0, 4 \n"  "b 80f \n"  "nop \n"  "movs r2, #1 \n"
    "80: \n"  "str r3, [r0, #40] \n"  "str r2, [r0, #104] \n"  "pop {r4, pc} \n"
    "51: cmp r1, #11 \n"  "bne 52f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c0, 5 \n"  "b 81f \n"  "nop \n"  "movs r2, #1 \n"
    "81: \n"  "str r3, [r0, #44] \n"  "str r2, [r0, #108] \n"  "pop {r4, pc} \n"
    "52: cmp r1, #12 \n"  "bne 53f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c0, 6 \n"  "b 82f \n"  "nop \n"  "movs r2, #1 \n"
    "82: \n"  "str r3, [r0, #48] \n"  "str r2, [r0, #112] \n"  "pop {r4, pc} \n"
    "53: cmp r1, #13 \n"  "bne 54f \n"
    "movs r2, #0 \n"  "mrc p14, 0, r3, c0, c0, 7 \n"  "b 83f \n"  "nop \n"  "movs r2, #1 \n"
    "83: \n"  "str r3, [r0, #52] \n"  "str r2, [r0, #116] \n"  "pop {r4, pc} \n"
  "54: \n"
    "movs r2, #2 \n"  "str r2, [r0, #116] \n"  /* index invalide : flag 2 */
    "pop {r4, pc} \n"
  );
}




/* ---------- helpers ---------- */

STATIC
UINT32
ReadCpacr (
  VOID
  )
{
  UINT32  Cpacr;
  __asm__ volatile ("mrc p15, 0, %0, c1, c0, 2" : "=r" (Cpacr));
  return Cpacr;
}

/* Lecture LBA0 bornée d'un BlockIo. ReadBlocks est un appel synchrone ; le
   watchdog couvre le cas où le pilote se bloque en interne (pas d'autre
   timeout possible sans TPL chiant). */
STATIC
EFI_STATUS
ReadLba0 (
  IN  EFI_BLOCK_IO_PROTOCOL *BlkIo,
  OUT UINT8                 *Buf  /* >= 512 o, aligne par l'appelant */
  )
{
  UINTN  Size;

  Size = (BlkIo->Media->BlockSize > 512U) ? BlkIo->Media->BlockSize : 512U;
  return BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, Size, Buf);
}

/* ---------- journal : noms courts des types d'enregistrement ---------- */

STATIC
CONST CHAR16 *
DjTypeName (
  IN UINT32  Type
  )
{
  switch (Type) {
  case DJ_T_HB:       return L"HB";
  case DJ_T_GMM_FAIL: return L"GMM_FAIL";
  case DJ_T_EBS_CALL: return L"EBS_CALL";
  case DJ_T_EBS_SIG:  return L"EBS_SIG";
  case DJ_T_RESET:    return L"RESET";
  case DJ_T_LD_PRE:   return L"LOADIMG+";
  case DJ_T_LD_POST:  return L"LOADIMG=";
  case DJ_T_SI_PRE:   return L"STARTIMG+";
  case DJ_T_SI_POST:  return L"STARTIMG=";
  case DJ_T_FIMD_A:   return L"FIMD_A";
  case DJ_T_FIMD_B:   return L"FIMD_B";
  case DJ_T_FIMD_C:   return L"FIMD_C";
  case DJ_T_DSIM:     return L"DSIM";
  case DJ_T_DRV:      return L"DRV_INIT";
  case DJ_T_STEP:     return L"STEP";
  case DJ_T_LAUNCH:   return L"LAUNCH";
  case DJ_T_WDT:      return L"WDT";
  case DJ_T_EBS_RET:  return L"EBS_RET";
  case DJ_T_EBS_FAIL: return L"EBS_FAIL";
  case DJ_T_GMM_KEY:  return L"GMM_KEY";
  case DJ_T_EBS_P1:   return L"EBS_P1";
  case DJ_T_EBS_P2:   return L"EBS_P2";
  case DJ_T_EBS_P3:   return L"EBS_P3";
  case DJ_T_EBS_P4:   return L"EBS_P4";
  case DJ_T_EBS_P5:   return L"EBS_P5";
  case DJ_T_EBS_P6:   return L"EBS_P6";
  case DJ_T_EBS_P7:   return L"EBS_P7";
  case DJ_T_MCT_IN:   return L"MCT_IN";
  case DJ_T_MCT_OUT:  return L"MCT_OUT";
  case DJ_T_REARM:    return L"REARM";
  default:            return L"?";
  }
}

/* ---------- helpers export anti-perte (GO tao 09/12) ----------
   DiagConnectAllOnce : ConnectController sur toutes les poignees
   (inconditionnel — jamais gate par le GPIO CD de la carte).
   DiagExportSnapshot : ecrit le snapshot du run precedent sur le volume
   marque kit (\EFI\Microsoft\Boot\bootarm.efi). Renvoie TRUE uniquement
   si Write+Flush+Close reussissent et que la taille ecrite est exacte.
   En cas d'echec le snapshot RESTE EN RAM (pool DiagTraceDxe jamais
   libere) — l'etape 16 bloque alors le lancement et re-tente sur touche. */

STATIC
VOID
DiagConnectAllOnce (
  VOID
  )
{
  EFI_STATUS  Status;

/* ConnectAll TOUJOURS (mode photo inclus) : l'app menu s'execute AVANT
   les connexions BDS (photo v4 : STEP 05, 0 handle BlockIo). Sans
   connexion, aucun volume SFS n'existerait — prealable de l'export. */
{
  EFI_HANDLE  *AllHs = NULL;
  UINTN       AllCount = 0, A, OkCount = 0;

  Status = gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &AllCount, &AllHs);
  if (!EFI_ERROR (Status) && (AllHs != NULL) && (AllCount > 0)) {
    for (A = 0; A < AllCount; A++) {
      if (!EFI_ERROR (gBS->ConnectController (AllHs[A], NULL, NULL, TRUE))) {
        OkCount++;
      }
    }
    FreePool (AllHs);
  }
  Print (L"  ConnectAll : %d poignees, %d connectees\n", (UINT32)AllCount, (UINT32)OkCount);
}
{
  EFI_HANDLE  *BlkHandles = NULL;
  UINTN       BlkCount = 0;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &BlkCount, &BlkHandles);
  if (!EFI_ERROR (Status) && (BlkHandles != NULL)) {
    Print (L"  BlockIo APRES ConnectAll : %d\n", (UINT32)BlkCount);
    FreePool (BlkHandles);
  } else {
    Print (L"  BlockIo APRES ConnectAll : 0 (%r)\n", Status);
  }
}

}

STATIC
BOOLEAN
DiagExportSnapshot (
  VOID
  )
{
  BOOLEAN       Ok = FALSE;

/* ---- EXPORT SNAPSHOT JOURNAL -> microSD (GO v4g, precautions
   GPT-6.2 : copie brute capturee AVANT toute modification du header ;
   volume identifie par marqueur kit bootarm.efi — AUCUNE ecriture hors
   volume marque, donc eMMC protege ; fichier unique par run ;
   Write/Flush/Close verifies ; primaire+inversee bruts, aucune
   reconstruction). ---- */
{
  DJ_SNAPSHOT  *Snap = NULL;
  EFI_STATUS    ExSt;

  ExSt = gBS->LocateProtocol (&gEfiDiagJournalSnapshotProtocolGuid, NULL, (VOID **)&Snap);
  if (EFI_ERROR (ExSt) || (Snap == NULL) ||
      (Snap->Magic != DJ_SNAP_MAGIC) || (Snap->Data == NULL) ||
      (Snap->Size != DJ_SNAP_SIZE))
  {
    Print (L"  export : snapshot absent (%r)\n", ExSt);
  } else {
    EFI_HANDLE                            *Shs = NULL;
    UINTN                                 Sc = 0, Sn;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL       *Sfs = NULL;
    EFI_FILE_PROTOCOL                     *ERoot = NULL, *EFile = NULL, *EWr = NULL;
    BOOLEAN                               KitFound = FALSE;
    EFI_STATUS                            OvSt, MkSt, NoSt, WrSt, FlSt, ClSt;
    CHAR16                                Name[24];
    UINT32                                Idx;
    UINTN                                 WrSize = Snap->Size;
    UINT32                                Sum = 0, Xor = 0;
    volatile UINT32                       *Pw;
    UINTN                                 Pn;

    OvSt = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Sc, &Shs);
    if (EFI_ERROR (OvSt) || (Sc == 0) || (Shs == NULL)) {
      Print (L"  export : aucun volume SFS (%r)\n", OvSt);
    } else {
      for (Sn = 0; (Sn < Sc) && !KitFound; Sn++) {
        if (EFI_ERROR (gBS->HandleProtocol (Shs[Sn], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) ||
            EFI_ERROR (Sfs->OpenVolume (Sfs, &ERoot)))
        {
          continue;
        }
        MkSt = ERoot->Open (ERoot, &EFile, L"\\EFI\\Microsoft\\Boot\\bootarm.efi",
                            EFI_FILE_MODE_READ, 0);
        if (!EFI_ERROR (MkSt)) {
          EFile->Close (EFile);
          KitFound = TRUE;   /* ERoot reste ouvert : volume d'export */
        } else {
          ERoot->Close (ERoot);
          ERoot = NULL;
        }
      }
      if (!KitFound) {
        Print (L"  export : marqueur kit absent — AUCUNE ecriture (eMMC protege)\n");
      } else {
        /* fichier unique par run : \DJ_b<boot>_<idx>.BIN */
        for (Idx = 1u; Idx < 100u; Idx++) {
          UnicodeSPrint (Name, sizeof (Name), L"\\DJ_b%02d_%02d.BIN",
                        (INT32)(Snap->BootSeqAtCapture & 0xFFu), (INT32)Idx);
          if (!EFI_ERROR (ERoot->Open (ERoot, &EWr, Name, EFI_FILE_MODE_READ, 0))) {
            EWr->Close (EWr);
            continue;
          }
          break;
        }
        NoSt = ERoot->Open (ERoot, &EWr, Name,
                            EFI_FILE_MODE_CREATE | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_READ, 0);
        if (EFI_ERROR (NoSt)) {
          Print (L"  export : creation %s impossible (%r)\n", Name, NoSt);
        } else {
          WrSt = EWr->Write (EWr, &WrSize, Snap->Data);
          FlSt = EWr->Flush (EWr);
          ClSt = EWr->Close (EWr);
          Pw = (volatile UINT32 *)Snap->Data;
          for (Pn = 0; Pn < Snap->Size / 4u; Pn++) {
            Sum += Pw[Pn];
            Xor ^= Pw[Pn];
          }
          Print (L"  EXPORT %s (%d Ko, capture boot %d) W=%r F=%r C=%r sum=%08x xor=%08x\n",
                 Name, (UINT32)(WrSize / 1024), (INT32)Snap->BootSeqAtCapture,
                 WrSt, FlSt, ClSt, Sum, Xor);
          if (EFI_ERROR (WrSt) || EFI_ERROR (FlSt) || EFI_ERROR (ClSt) ||
              (WrSize != Snap->Size))
          {
            Print (L"  export INCOMPLET — verifier la carte\n");
          }
          else
          {
            Ok = TRUE;   /* W/F/C success + taille exacte */
          }
        }
        if (KitFound && (ERoot != NULL)) {
          ERoot->Close (ERoot);
        }
      }
      if (Shs != NULL) {
        FreePool (Shs);
      }
    }
  }
}
  return Ok;
}

/* ---------- main ---------- */

EFI_STATUS
EFIAPI
DiagSeqMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                 Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  UINT32                     Reg;
  UINT32                     Gpx0Dat;
  UINT32                     Gpx2Dat;
  UINT32                     Cdetect;
  EFI_HANDLE                 *Handles;
  UINTN                      Count;
  UINTN                      Idx;
  UINTN                      SdHandles;
  EFI_BLOCK_IO_PROTOCOL      *BlkIo;
  EFI_BLOCK_IO_PROTOCOL      *SdBlkIo;
  VOID                       *Buf;
  UINTN                      Pass;
  UINTN                      KeyCount;
  EFI_INPUT_KEY              Key;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL          *Root;
  EFI_FILE_PROTOCOL          *File;
  EFI_FILE_INFO              *Info;
  UINT8                      InfoBuf[1024];
  UINTN                      Size;
  UINTN                      Entry;
  EFI_STATUS                 RdStatus;
  BOOLEAN                    ExportOk;

  Buf = NULL;
  ExportOk = FALSE;
  SdBlkIo = NULL;

  /* ---------------- STEP 00 : bannière ---------------- */
  StepStart (L"STEP 00 BANNER");
  Print (L"DiagSeq %s — sequence diagnostique autonome\n", DIAGSEQ_VERSION);
  Print (L"Firmware: %s rev 0x%08x  UEFI 0x%x\n",
        gST->FirmwareVendor, (UINT32) gST->FirmwareRevision,
        (UINT32) ((gST->Hdr.Revision >> 16) & 0xFFFF));
  Print (L"Regles: lecture seule, watchdog %d s par etape, aucune interaction\n",
         (UINT32) WATCHDOG_SECONDS);
  StepDone (L"STEP 00");

  /* ---------------- STEP 01 : GOP ---------------- */
  StepStart (L"STEP 01 GOP");
  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **) &Gop);
  if (EFI_ERROR (Status)) {
    Print (L"  GOP absent (%r) — sortie texte impossible\n", Status);
  } else {
    Print (L"  mode=%d/%d %dx%d base=0x%08x size=0x%x\n",
           (UINT32) Gop->Mode->Mode, (UINT32) Gop->Mode->MaxMode,
           (UINT32) Gop->Mode->Info->HorizontalResolution,
           (UINT32) Gop->Mode->Info->VerticalResolution,
           (UINT32) Gop->Mode->FrameBufferBase,
           (UINT32) Gop->Mode->FrameBufferSize);
  }
  StepDone (L"STEP 01");

  /* ---------------- STEP 02 : CPACR ---------------- */
  StepStart (L"STEP 02 CPACR");
  Reg = ReadCpacr ();
  Print (L"  CPACR=0x%08x CP10=%d CP11=%d => VFP %a\n",
         Reg,
         (INT32) ((Reg >> 20) & 0x3U),
         (INT32) ((Reg >> 22) & 0x3U),
         (((Reg >> 20) & 0x3U) == 0x3U) ? "ACTIVE" : "DESACTIVE");
  StepDone (L"STEP 02");

  /* ---------------- STEP 03 : GPIO ---------------- */
  StepStart (L"STEP 03 GPIO");
  Gpx0Dat = MmioRead32 (0x13400000u + 0x0C04u);
  Gpx2Dat = MmioRead32 (0x13400000u + 0x0C44u);
  Print (L"  GPX0DAT=0x%08x (vol=0x%x home=0x%x)\n",
         Gpx0Dat, (UINT32) ((Gpx0Dat >> 2) & 1U), (UINT32) ((Gpx0Dat >> 5) & 1U));
  Print (L"  GPX2DAT=0x%08x (power=0x%x) (CD bit4=%d => carte %a)\n",
         Gpx2Dat, (UINT32) ((Gpx2Dat >> 2) & 1U),
         (UINT32) ((Gpx2Dat >> 4) & 1U),
         ((Gpx2Dat & 0x10u) == 0u) ? "PRESENTE" : "ABSENTE");
  StepDone (L"STEP 03");

  /* ---------------- STEP 04 : dw_mmc.2 regs ---------------- */
  StepStart (L"STEP 04 DWMMC2");
  Cdetect = MmioRead32 (0x12220000u + 0x050u);
  Print (L"  CTRL   =0x%08x\n", MmioRead32 (0x12220000u + 0x000u));
  Print (L"  CTYPE  =0x%08x\n", MmioRead32 (0x12220000u + 0x018u));
  Print (L"  TMOUT  =0x%08x\n", MmioRead32 (0x12220000u + 0x014u));
  Print (L"  STATUS =0x%08x\n", MmioRead32 (0x12220000u + 0x048u));
  Print (L"  RINTSTS =0x%08x\n", MmioRead32 (0x12220000u + 0x044u));
  Print (L"  FIFOCNT=0x%08x\n", MmioRead32 (0x12220000u + 0x04Cu));
  Print (L"  CDETECT=0x%08x (bit0=%d => %a)\n",
         Cdetect, (UINT32) (Cdetect & 1U),
         ((Cdetect & 1u) == 0u) ? "CARTE PRESENTE" : "ABSENTE");
  StepDone (L"STEP 04");

  /* ---------------- STEP 05 : BlockIo enum (aucun I/O) ---------------- */
  StepStart (L"STEP 05 BLKIO-ENUM");
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Print (L"  LocateHandleBuffer -> %r count=%d\n", Status, (UINT32) Count);
  } else {
    Print (L"  %d handle(s) BlockIo\n", (UINT32) Count);
    for (Idx = 0; Idx < Count; Idx++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo)) ||
          (BlkIo->Media == NULL))
      {
        continue;
      }
      Print (L"  [%d] Logical=%d Removable=%d Present=%d BlockSize=%d LastBlock=0x%x\n",
             (UINT32) Idx,
             (INT32) BlkIo->Media->LogicalPartition,
             (INT32) BlkIo->Media->RemovableMedia,
             (INT32) BlkIo->Media->MediaPresent,
             (UINT32) BlkIo->Media->BlockSize,
             (UINT32) BlkIo->Media->LastBlock);
    }
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  StepDone (L"STEP 05");

  /* ---------------- STEP 06 : eMMC LBA0 ---------------- */
  StepStart (L"STEP 06 EMMC-LBA0");
  Buf = AllocateAlignedPages (1, 16);
  if (Buf == NULL) {
    Print (L"  alloc echouee\n");
  } else {
    Handles = NULL;
    Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
    Pass    = 0;
    if (!EFI_ERROR (Status)) {
      for (Idx = 0; Idx < Count; Idx++) {
        if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo)) ||
            (BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent ||
            BlkIo->Media->RemovableMedia || BlkIo->Media->LogicalPartition)
        {
          continue;  /* disque entier eMMC uniquement */
        }
        Status = ReadLba0 (BlkIo, Buf);
        Print (L"  eMMC ReadBlocks(LBA0) -> %r ; octets[0..7]:", Status);
        for (Reg = 0; Reg < 8; Reg++) {
          Print (L" %02x", ((UINT8 *) Buf)[Reg]);
        }
        Print (L"\n");
        Pass++;
        break;
      }
    }
    if (Pass == 0) {
      Print (L"  aucun disque entier eMMC trouve\n");
    }
    if (Handles != NULL) {
      FreePool (Handles);
    }
  }
  StepDone (L"STEP 06");

  /* ---------------- STEP 07 : handles SD ---------------- */
  StepStart (L"STEP 07 SD-HANDLES");
  Handles   = NULL;
  SdHandles = 0;
  SdBlkIo   = NULL;
  Status    = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status)) {
    for (Idx = 0; Idx < Count; Idx++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo)) ||
          (BlkIo->Media == NULL))
      {
        continue;
      }
      if (BlkIo->Media->RemovableMedia || BlkIo->Media->LogicalPartition) {
        Print (L"  [%d] %a LastBlock=0x%x (%d Mo) Present=%d\n",
               (UINT32) Idx,
               BlkIo->Media->RemovableMedia ? "SD" : "PART",
               (UINT32) BlkIo->Media->LastBlock,
               (UINT32) (((UINT64)(BlkIo->Media->LastBlock + 1) * 512ULL) / 1048576ULL),
               (INT32) BlkIo->Media->MediaPresent);
        if ((SdHandles == 0) && BlkIo->Media->RemovableMedia && BlkIo->Media->MediaPresent) {
          SdBlkIo = BlkIo;
        }
        SdHandles++;
      }
    }
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  if (SdHandles == 0) {
    Print (L"  AUCUN handle SD/partition => enumeration SD en echec (avec carte inseree ?)\n");
  }
  StepDone (L"STEP 07");

  /* ---------------- STEP 08 : SD LBA0 ---------------- */
  StepStart (L"STEP 08 SD-LBA0");
  if ((Buf == NULL) || (SdBlkIo == NULL)) {
    Print (L"  SKIP (pas de handle SD)\n");
  } else {
    Status = ReadLba0 (SdBlkIo, Buf);
    Print (L"  SD ReadBlocks(LBA0) -> %r\n", Status);
    if (!EFI_ERROR (Status)) {
      Print (L"  octets[0..15]:");
      for (Reg = 0; Reg < 16; Reg++) {
        Print (L" %02x", ((UINT8 *) Buf)[Reg]);
      }
      Print (L"\n");
      if ((((UINT8 *) Buf)[510] == 0x55) && (((UINT8 *) Buf)[511] == 0xAA)) {
        Print (L"  signature 0x55AA ; type part[0]=0x%02x (0x0C attendu FAT32 LBA)\n",
               (UINT32) ((UINT8 *) Buf)[0x1C2]);
      } else {
        Print (L"  pas de signature MBR 0x55AA\n");
      }
    }
  }
  StepDone (L"STEP 08");

  /* ---------------- STEP 09 : SFS + racines ---------------- */
  StepStart (L"STEP 09 SFS-LIST");
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Print (L"  %d volume(s) SFS (%r) => AUCUN FAT monte\n", (UINT32) Count, Status);
  } else {
    Print (L"  %d volume(s) SFS\n", (UINT32) Count);
    for (Idx = 0; Idx < Count; Idx++) {
      Print (L"  == volume [%d] ==\n", (UINT32) Idx);
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **) &Fs)) ||
          EFI_ERROR (Fs->OpenVolume (Fs, &Root)))
      {
        Print (L"  OpenVolume ECHEC\n");
        continue;
      }
      for (Entry = 0; Entry < 6; Entry++) {
        Size     = sizeof (InfoBuf);
        RdStatus = Root->Read (Root, &Size, InfoBuf);
        if (EFI_ERROR (RdStatus) || (Size == 0)) {
          break;
        }
        Info = (EFI_FILE_INFO *) InfoBuf;
        Print (L"   %s%s %d o\n",
               Info->FileName,
               (Info->Attribute & EFI_FILE_DIRECTORY) ? L"/" : L"",
               (UINT32) Info->FileSize);
      }
      Root->Close (Root);
    }
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  StepDone (L"STEP 09");

  /* ---------------- STEP 10 : fichiers cibles ---------------- */
  StepStart (L"STEP 10 TARGETS");
  {
    CONST CHAR16 *Targets[] = {
      L"\\EFI\\Microsoft\\Boot\\bootarm.efi",
      L"\\EFI\\Boot\\bootarm.efi",
      L"\\EFI\\Microsoft\\Boot\\BCD",
      L"\\Boot\\boot.sdi",
      L"\\sources\\boot.wim",
      NULL
    };
    UINTN  T;

    Handles = NULL;
    Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (Status) || (Count == 0)) {
      Print (L"  aucun volume SFS => SKIP\n");
    } else {
      for (Idx = 0; Idx < Count; Idx++) {
        if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **) &Fs)) ||
            EFI_ERROR (Fs->OpenVolume (Fs, &Root)))
        {
          continue;
        }
        for (T = 0; Targets[T] != NULL; T++) {
          Status = Root->Open (Root, &File, (CHAR16 *) Targets[T], EFI_FILE_MODE_READ, 0);
          if (!EFI_ERROR (Status)) {
            Size = sizeof (InfoBuf);
            Info = (EFI_FILE_INFO *) InfoBuf;
            if (!EFI_ERROR (File->GetInfo (File, &gEfiFileInfoGuid, &Size, Info))) {
              Print (L"  OK  %s (%d o)\n", Targets[T], (UINT32) Info->FileSize);
            } else {
              Print (L"  OK  %s\n", Targets[T]);
            }
            File->Close (File);
          } else {
            Print (L"  --  %s -> %r\n", Targets[T], Status);
          }
        }
        Root->Close (Root);
      }
    }
    if (Handles != NULL) {
      FreePool (Handles);
    }
  }
  StepDone (L"STEP 10");

  /* ---------------- STEP 11 : carte mémoire ---------------- */
  StepStart (L"STEP 11 MEMMAP");
  {
    UINTN                 MemMapSize = 0;
    UINTN                 MapKey;
    UINTN                 DescSize;
    UINT32                DescVersion;
    EFI_MEMORY_DESCRIPTOR *Map;
    EFI_MEMORY_DESCRIPTOR *D;
    UINTN                 N;
    UINTN                 I;
    UINT64                FreeTotal = 0;
    UINT64                BestBelow2G = 0;
    UINT64                BestBelow4G = 0;
    UINT64                RunPages = 0;
    UINT64                RunStart = 0;

    Status = gBS->GetMemoryMap (&MemMapSize, NULL, &MapKey, &DescSize, &DescVersion);
    if (Status != EFI_BUFFER_TOO_SMALL) {
      if (EFI_ERROR (Status)) {
        Print (L"  GetMemoryMap(size) -> %r\n", Status);
      }
    }
    MemMapSize += 0x400;
    Map = AllocatePool (MemMapSize);
    if (Map == NULL) {
      Print (L"  alloc echouee\n");
    } else {
      Status = gBS->GetMemoryMap (&MemMapSize, Map, &MapKey, &DescSize, &DescVersion);
      if (EFI_ERROR (Status)) {
        Print (L"  GetMemoryMap -> %r\n", Status);
      } else {
        N = MemMapSize / DescSize;
        for (I = 0; I < N; I++) {
          D = (EFI_MEMORY_DESCRIPTOR *) ((UINT8 *) Map + I * DescSize);
          if (D->Type == EfiConventionalMemory) {
            FreeTotal += D->NumberOfPages;
            if ((RunPages != 0) && ((RunStart + RunPages * 4096) == D->PhysicalStart)) {
              RunPages += D->NumberOfPages;
            } else {
              if (RunPages != 0) {
                if ((RunStart < 0x80000000UL) && (RunPages * 4096 > BestBelow2G)) {
                  BestBelow2G = RunPages * 4096;
                }
                if ((RunStart < 0x100000000UL) && (RunPages * 4096 > BestBelow4G)) {
                  BestBelow4G = RunPages * 4096;
                }
              }
              RunStart = D->PhysicalStart;
              RunPages = D->NumberOfPages;
            }
          }
        }
        if (RunPages != 0) {
          if ((RunStart < 0x80000000UL) && (RunPages * 4096 > BestBelow2G)) {
            BestBelow2G = RunPages * 4096;
          }
          if ((RunStart < 0x100000000UL) && (RunPages * 4096 > BestBelow4G)) {
            BestBelow4G = RunPages * 4096;
          }
        }
        Print (L"  %d descripteurs ; libre total=%d Mo\n",
               (UINT32) N, (UINT32) (FreeTotal * 4096 / 1048576));
        Print (L"  contigu max <2G=%d Mo ; <4G=%d Mo (ramkit RT81 = 213 Mo)\n",
               (UINT32) (BestBelow2G / 1048576), (UINT32) (BestBelow4G / 1048576));
      }
      FreePool (Map);
    }
  }
  StepDone (L"STEP 11");

  /* ---------------- STEP 12 : keypad (optionnel) ---------------- */
  StepStart (L"STEP 12 KEYPAD");
  KeyCount = 0;
  /* v5C : plus d'attente 8 s (demande tao) — poll unique non bloquant */
  if (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) == EFI_SUCCESS) {
    KeyCount++;
    Print (L"  touche #%d: scan=0x%02x char=0x%02x\n",
           (UINT32) KeyCount, (UINT32) Key.ScanCode, (UINT32) Key.UnicodeChar);
  }
  Print (L"  %d touche(s) recue(s) (poll unique, v5C)\n", (UINT32) KeyCount);
  StepDone (L"STEP 12");

  /* ---------------- STEP 13 : fin de sequence de base ---------------- */
  StepStart (L"STEP 13 COMPLETE");
  Print (L"  SEQUENCE COMPLETE — 13/13 etapes de base passees\n");
  Print (L"  Environnement UEFI de base STABLE si l'ecran reste ici.\n");
  StepDone (L"STEP 13");

  /* ---------------- STEP 14 : journal du run precedent (0x9E000000) ---------------- */
  /* ---------------- STEP 13B : CONNECTALL + EXPORT ANTI-PERTE ----------------
     Correctif v4i (GPT-6.2) : le snapshot du run precedent est exporte sur
     la microSD AVANT tout decodage du journal — un crash du lecteur (cf. bug
     LastIdx du v4h, Data Abort 0x56FB5FC0) ne peut plus faire perdre les
     donnees. ConnectAll INCONDITIONNEL : jamais gate par le GPIO CD de la
     carte (les lectures CDETECT/GPX2 des STEP 03/04 sont indicatives). */
  StepStart (L"STEP 13B CONNECT+EXPORT");
  {
    /* ConnectAll inconditionnel + export anti-perte AVANT tout decodage
       (correctif v4i). Un seul essai ici : en cas d'echec le snapshot
       reste en RAM, l'affichage 14/15/15BIS continue (photos), et le
       lancement de l'etape 16 sera BLOQUE avec retry sur touche. */
    DiagConnectAllOnce ();
    ExportOk = DiagExportSnapshot ();
    if (!ExportOk) {
      Print (L"  *** EXPORT EN ECHEC — snapshot CONSERVE EN RAM ***\n");
      Print (L"  *** nouvelle tentative a l'etape 16 ; lancement Windows BLOQUE ***\n");
    }
  }
  StepDone (L"STEP 13B");

  StepStart (L"STEP 14 PREVLOG");
  {
    volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;
    volatile DJ_RECORD *R;
    UINT32              N, I, PrevSeq, Shown;
    /* GPT-6.2 : bornes independantes du header (valeurs corrompues).
       Toute boucle du STEP 14 utilise ces copies cappees. */
    UINT32              RecCountC, PrevCountC;

    if (H->HdrMagic != DJ_HDR_MAGIC) {
      Print (L"  journal VIDE — premier boot (ou DRAM perdue au reset)\n");
    } else {
      Print (L"  magic OK — boot_seq=%d (precedent=%d)\n", H->BootSeq, H->PrevBootSeq);
      RecCountC  = (H->RecCount    <= DJ_MAX_RECORDS) ? H->RecCount    : DJ_MAX_RECORDS;
      PrevCountC = (H->PrevRecCount <= DJ_MAX_RECORDS) ? H->PrevRecCount : DJ_MAX_RECORDS;
      if (H->SigCheck == DJ_SIG_MAGIC) {
        Print (L"  signature 0x%08x OK : PERSISTANCE PROUVEE a travers le reset\n", H->SigCheck);
      } else {
        Print (L"  signature 0x%08x INVALIDE : contenu altere ou perdu\n", H->SigCheck);
      }
      Print (L"  run precedent : %d enregistrements, %d heartbeats\n", H->PrevRecCount, H->PrevHbCount);

      /* ---- RAW : dump sans filtre (diagnostic integrite journal) ---- */
      {
        UINT32  J, Ix;

        Print (L"  RAW hdr : boot=%d recs=%d hb=%d prev=%d/%d/%d sig=%08x guard=%d build=%08x\n",
               H->BootSeq, H->RecCount, H->HbCount, H->PrevBootSeq, H->PrevRecCount,
               H->PrevHbCount, H->SigCheck, H->LaunchBootSeq, H->BuildId);
        Print (L"  RAW rec[0..3] :\n");
        for (J = 0; (J < 4u) && (J < RecCountC); J++) {
          R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)J * DJ_REC_SIZE);
          Print (L"   #%d m=%08x s=%d b=%d hb=%d t=%02x a=%08x\n",
                 J, R->RecMagic, R->Seq, R->BootSeq, R->Hb, R->Type, R->Arg);
        }
        Print (L"  RAW frontier [%d..%d] :\n",
               (PrevCountC > 3u) ? (PrevCountC - 3u) : 0u,
               (PrevCountC + 3u < RecCountC) ? (PrevCountC + 3u) : (RecCountC - 1u));
        for (J = (PrevCountC > 3u) ? (PrevCountC - 3u) : 0u;
             J < PrevCountC + 4u;
             J++)
        {
          /* frontier DYNAMIQUE bornee par les records reellement ecrits */
          if (J >= DJ_MAX_RECORDS) {
            break;
          }
          if (J >= RecCountC) {
            break;
          }
          R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)J * DJ_REC_SIZE);
          Print (L"   #%d m=%08x s=%d b=%d hb=%d t=%02x a=%08x\n",
                 J, R->RecMagic, R->Seq, R->BootSeq, R->Hb, R->Type, R->Arg);
        }
        {
          volatile UINT32  *P = (volatile UINT32 *)(UINTN)DJ_PHASE_BASE;
          Print (L"  RAW phases : magic=%08x boot=%d inv=%08x invboot=%d\n",
                 P[0], P[1], P[2], P[3]);
          for (Ix = 0; Ix < DJ_PHASE_SLOTS; Ix++) {
            if (P[4 + (Ix * 8)] != 0u) {
              Print (L"   slot%d t=%02x a=%08x hb=%d ring=%d | inv t=%08x a=%08x\n",
                     Ix, P[4 + (Ix * 8)], P[4 + (Ix * 8) + 1],
                     P[4 + (Ix * 8) + 2], P[4 + (Ix * 8) + 3],
                     P[4 + (Ix * 8) + 4], P[4 + (Ix * 8) + 5]);
            }
          }
        }
      }

      PrevSeq = H->BootSeq - 1u;
      N = PrevCountC;

      /* ---- EVENEMENTS CRITIQUES : dernier de chaque type, hors heartbeat ---- */
      {
        CONST UINT8  CritTypes[] = {
          DJ_T_LAUNCH, DJ_T_LD_POST, DJ_T_SI_POST, DJ_T_EBS_CALL,
          DJ_T_EBS_RET, DJ_T_EBS_SIG, DJ_T_EBS_FAIL, DJ_T_RESET,
          DJ_T_WDT, DJ_T_GMM_FAIL, DJ_T_GMM_KEY,
          DJ_T_EBS_P1, DJ_T_EBS_P2, DJ_T_EBS_P3, DJ_T_EBS_P4,
          DJ_T_EBS_P5, DJ_T_EBS_P6, DJ_T_EBS_P7,
          DJ_T_MCT_IN, DJ_T_MCT_OUT
        };
        UINT32       LastIdx[20];
        UINT32       C;
        UINT32       Nall;
        BOOLEAN      EbsSeen = FALSE;

        /* FIX v4i - crash Data Abort 0x56FB5FC0/FC8 du v4h : LastIdx DOIT
           etre initialise. Sans init, tout type critique sans occurrence
           dans le ring garde le garbage de pile comme index de record, et la
           boucle d'affichage dereference R = DJ_BASE + 64 + idx*32 sauvage
           (prouve par desassemblage du v4h : lecture ldr.w [r12] sans init
           de la pile a sp+0x98, bloc CRITIQUES base ~0x56FB3000). Bug
           present depuis le scan tolerant v4f (affichages incoherents :
           seq negatifs, hb gigantesques), devenu fatal en v4h. */
        for (C = 0; C < 20; C++) {
          LastIdx[C] = 0xFFFFFFFFu;
        }

        /* scan TOLERANT : la corruption 1->0 ne doit plus masquer les
           evenements — pas d'arret sur magie invalide, plausibilite sur
           bootseq, et balayage MULTI-BOOTS de TOUT le ring (cumulatif) :
           la derniere occurrence de chaque type est affichee avec son
           boot d'origine -> le run v4e (BootSeq=1) reste lisible. */
        {
          Nall = RecCountC;
          for (I = 0; I < Nall; I++) {
            UINT32  Ty;
            UINT32  Bq;

            R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)I * DJ_REC_SIZE);
            if (R->RecMagic == DJ_INV_MAGIC) {
              Ty = ~R->Type;     /* compagnon inverse : decoder par inversion */
              Bq = ~R->BootSeq;
            } else {
              Ty = R->Type;
              Bq = R->BootSeq;
            }
            if ((Bq == 0u) || (Bq > H->BootSeq)) {
              continue;
            }
            if (Ty == DJ_T_EBS_SIG) {
              EbsSeen = TRUE;
            }
            for (C = 0; C < 20; C++) {
              if (Ty == CritTypes[C]) {
                LastIdx[C] = I;
              }
            }
          }
        }
        Print (L"  ---- CRITIQUES TOLERANTS (multi-boots, derniere occurence/type) ----\n");
        {
          BOOLEAN  Any = FALSE;

          for (C = 0; C < 20; C++) {
            if ((LastIdx[C] == 0xFFFFFFFFu) || (LastIdx[C] >= Nall)) {
              continue;
            }
            {
              volatile DJ_RECORD  *Rp;
              UINT32               Ty, Sq, Bq, Hb2, Ar, OkPair;

              R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)LastIdx[C] * DJ_REC_SIZE);
              if (R->RecMagic == DJ_INV_MAGIC) {
                Ty = ~R->Type;  Sq = ~R->Seq;  Bq = ~R->BootSeq;
                Hb2 = ~R->Hb;  Ar = ~R->Arg;
                OkPair = 0;
                if (LastIdx[C] > 0) {
                  Rp = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)(LastIdx[C] - 1u) * DJ_REC_SIZE);
                  if (Rp->RecMagic == DJ_REC_MAGIC) {
                    OkPair = (Rp->Arg == Ar) && (Rp->BootSeq == Bq) && (Rp->Type == Ty);
                  }
                }
              } else {
                Ty = R->Type;  Sq = R->Seq;  Bq = R->BootSeq;
                Hb2 = R->Hb;  Ar = R->Arg;
                OkPair = 0;
                if (LastIdx[C] + 1u < Nall) {
                  Rp = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)(LastIdx[C] + 1u) * DJ_REC_SIZE);
                  if (Rp->RecMagic == DJ_INV_MAGIC) {
                    OkPair = (~Rp->Arg == Ar) && (~Rp->BootSeq == Bq) && (~Rp->Type == Ty);
                  }
                }
              }
              Print (L"  #%04d b=%d hb=%04d %s a=%08x [%s]\n",
                     Sq, Bq, Hb2, DjTypeName (Ty), Ar,
                     OkPair ? L"ok" : L"?");
              Any = TRUE;
            }
          }
          if (!Any) {
            Print (L"  (aucun)\n");
          }
        }
        if (EbsSeen) {
          Print (L"  EBS_SIG = handoff UEFI VALIDE — PAS une preuve d'execution du noyau\n");
        }
      }

      /* ---- PHASES EBS : affichage BRUT, sans gate de magie (corruption
         1->0 constatee : le magic DJPH peut etre altere alors que les slots
         restent exploitables ; le boot du bloc est affiche pour juger) ---- */
      {
        volatile UINT32  *P = (volatile UINT32 *)(UINTN)DJ_PHASE_BASE;
        UINT32            K, A0, B0, A1, B1, A2, B2, Rk;
        UINT32            Pseen = 0;

        Print (L"  ---- PHASES EBS (bloc fixe, primaire+inverse, boot=%d) ----\n", P[1]);
        for (K = 0; K < DJ_PHASE_SLOTS; K++) {
          A0 = P[4 + (K * 8)];        B0 = P[4 + (K * 8) + 4];
          A1 = P[4 + (K * 8) + 1];    B1 = P[4 + (K * 8) + 5];
          A2 = P[4 + (K * 8) + 2];    B2 = P[4 + (K * 8) + 6];
          Rk = P[4 + (K * 8) + 3];
          if ((A0 >= DJ_T_EBS_P1) && (A0 <= DJ_T_MCT_OUT)) {
            /* integrite : A == ~B si sain ; reconstruction A | ~B */
            if ((A0 == ~B0) && (A1 == ~B1) && (A2 == ~B2)) {
              Print (L"  %s a=%08x hb=%04d ring=%d [ok]\n",
                     DjTypeName (A0), A1, A2, Rk);
            } else {
              Print (L"  %s a=%08x hb=%04d ring=%d [ALTERE, reconstruit hb=%d]\n",
                     DjTypeName (A0), A1 | ~B1, A2 | ~B2, Rk, A2 | ~B2);
            }
            Pseen++;
          }
        }
        if (Pseen == 0) {
          Print (L"  (aucun slot de phase valide)\n");
        }
      }

      /* ---- queue : 14 derniers enregistrements, bruit inclus ---- */
      Shown = 0;
      for (I = N; (I > 0) && (Shown < 14); I--) {
        R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)(I - 1u) * DJ_REC_SIZE);
        /* tolerance : magie alteree ne stoppe plus le scan */
        if (R->RecMagic != DJ_REC_MAGIC) {
          continue;
        }
        if (R->BootSeq != PrevSeq) {
          continue;
        }
        Print (L"  #%04d hb=%04d %s arg=0x%08x d=0x%04x%08x\n",
               R->Seq, R->Hb, DjTypeName (R->Type), R->Arg,
               (UINT32)(R->Data >> 32), (UINT32)R->Data);
        Shown++;
      }
      if (Shown == 0) {
        Print (L"  (aucun enregistrement du run precedent)\n");
      }
    }
  }
  StepDone (L"STEP 14");

  /* ---------------- STEP 15 : etats FIMD/DSI avant lancement ---------------- */
  StepStart (L"STEP 15 FIMD-DSI");
  {
    UINT32  V0 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDCON0);
    UINT32  V1 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDCON1);
    UINT32  W0 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_WINCON0);
    UINT32  SC = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_SHADOWCON);
    UINT32  TC = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_TRIGCON);
    UINT32  BA = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDW00ADD0B0);

    /* DSIM0 non mappe dans la table MMU plateforme : lecture interdite
       (Data Abort prouve par le v4, PC 0x5BED9D28) */
    Print (L"  VIDCON0=0x%08x VIDCON1=0x%08x WINCON0=0x%08x\n", V0, V1, W0);
    Print (L"  SHADOWCON=0x%08x TRIGCON=0x%08x BUF0=0x%08x\n", SC, TC, BA);
    Print (L"  (DSIM0 non mappe — aucune lecture)\n");

    /* ---- verification : descripteurs UEFI reellement remis a winload
       couvrant le journal (0x9E000000, attendu type 0 = EfiReservedMemory)
       et le framebuffer (0x67000000, attendu type 11 = EfiMemoryMappedIO) ---- */
    {
      UINTN                 MmSize = 0;
      UINTN                 MmKey;
      UINTN                 DSize;
      UINT32                DVer;
      EFI_MEMORY_DESCRIPTOR *Mm;
      EFI_MEMORY_DESCRIPTOR *Dp;
      UINTN                 Nn, U, Q;
      UINT64                Probe[2];

      Probe[0] = 0x9E000000ULL;
      Probe[1] = 0x67000000ULL;
      if (gBS->GetMemoryMap (&MmSize, NULL, &MmKey, &DSize, &DVer) == EFI_BUFFER_TOO_SMALL) {
        MmSize += 0x400;
        Mm = AllocatePool (MmSize);
        if ((Mm != NULL) && !EFI_ERROR (gBS->GetMemoryMap (&MmSize, Mm, &MmKey, &DSize, &DVer))) {
          Nn = MmSize / DSize;
          for (Q = 0; Q < 2u; Q++) {
            for (U = 0; U < Nn; U++) {
              Dp = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Mm + U * DSize);
              if ((Probe[Q] >= Dp->PhysicalStart) &&
                  (Probe[Q] < (Dp->PhysicalStart + (Dp->NumberOfPages * 4096ULL))))
              {
                Print (L"  MAP 0x%08x : type=%d pages=%d attr=0x%08x\n",
                       (UINT32)Probe[Q], (UINT32)Dp->Type,
                       (UINT32)Dp->NumberOfPages, (UINT32)Dp->Attribute);
                break;
              }
            }
          }
          Print (L"  (legend type : 0=Reserved 7=Conventional 11=MemoryMappedIO)\n");
          FreePool (Mm);
        } else {
          Print (L"  MAP : GetMemoryMap indisponible\n");
          if (Mm != NULL) {
            FreePool (Mm);
          }
        }
      }
    }
    {
      EFI_TPL  Tpl = gBS->RaiseTPL (TPL_CALLBACK);
      DjWrite (DJ_T_FIMD_A, 0, ((UINT64)V1 << 32) | V0);
      DjWrite (DJ_T_FIMD_B, 0, ((UINT64)SC << 32) | W0);
      DjWrite (DJ_T_FIMD_C, 0, ((UINT64)BA << 32) | TC);
      gBS->RestoreTPL (Tpl);
    }
  }
  StepDone (L"STEP 15");

  /* ---------------- STEP 15BIS : ACPI AUDIT (GO P0) ----------------
     Lectures pures uniquement : aucune ecriture CNTFRQ, aucun SMC,
     aucune modification persistante. Les lectures CNTPCT/CNTKCTL sont
     elles-memes le test de permission (un acces interdit = exception). */
  StepStart (L"STEP 15BIS ACPI-AUDIT");
  {
    UINT32  Cntfrq, Cntkctl, Mpidr;
    UINT64  Cntpct0, Cntpct1, Mct0, Mct1, Dcp, Dm, DerivHz;
    EFI_CONFIGURATION_TABLE  *Ct;
    UINTN   Idx;
    UINT8   *Rsdp = NULL;
    UINT8   *Xsdt = NULL;
    UINT32  XLen, XCount, Xe, Ki, Sum;
    UINT8   *T;
    UINT32  TL, TSum, Offs, TType, TLen2, Nstruct;
    CHAR8   Sig[5];
    CHAR16  SigW[5];

    /* --- 1. timer generique : CNTFRQ + CNTPCT vs MCT (reference 24 MHz) --- */
    Cntfrq  = ReadCntfrq ();
    Cntkctl = ReadCntkctl ();
    Mpidr   = ReadMpidr ();
    Cntpct0 = ReadCntpct ();
    Mct0    = GetPerformanceCounter ();
    MicroSecondDelay (50000);
    Cntpct1 = ReadCntpct ();
    Mct1    = GetPerformanceCounter ();
    Dcp = Cntpct1 - Cntpct0;
    Dm  = Mct1 - Mct0;
    DerivHz = (Dm > 0) ? ((Dcp * 24000000ULL) / Dm) : 0;
    Print (L"  CNTFRQ=%d Hz  CNTKCTL=0x%08x  MPIDR=0x%08x\n", Cntfrq, Cntkctl, Mpidr);
    Print (L"  CNTPCT delta(50ms)=%lu  MCT delta=%lu  -> CNTPCT ~ %lu Hz\n",
           (UINT64)Dcp, (UINT64)Dm, (UINT64)DerivHz);
    Print (L"  (lectures seules : aucune ecriture, aucun SMC)\n");

    /* --- 2. RSDP via la table de configuration EFI --- */
    Ct = gST->ConfigurationTable;
    for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
      if (CompareGuid (&Ct[Idx].VendorGuid, &gEfiAcpiTableGuid) ||
          CompareGuid (&Ct[Idx].VendorGuid, &gEfiAcpi20TableGuid))
      {
        Rsdp = (UINT8 *)Ct[Idx].VendorTable;
        break;
      }
    }
    if (Rsdp == NULL) {
      Print (L"  RSDP : ABSENT de la table de configuration EFI\n");
    } else {
      UINT32  RLen;
      UINT32  Sum2;

      Sum = 0;
      for (Ki = 0; Ki < 20; Ki++) {
        Sum += Rsdp[Ki];
      }
      Print (L"  RSDP @%p rev=%d cksum20=%s",
             Rsdp, (INT32)Rsdp[15], ((Sum & 0xFF) == 0) ? L"OK" : L"BAD");
      if (Rsdp[15] >= 2) {
        RLen = (UINT32)Rsdp[20] | ((UINT32)Rsdp[21] << 8) |
               ((UINT32)Rsdp[22] << 16) | ((UINT32)Rsdp[23] << 24);
        Sum2 = 0;
        for (Ki = 0; Ki < RLen; Ki++) {
          Sum2 += Rsdp[Ki];
        }
        Print (L" len=%d cksumExt=%s", RLen, ((Sum2 & 0xFF) == 0) ? L"OK" : L"BAD");
        Xsdt = (UINT8 *)(UINTN)(
                 (UINT64)Rsdp[24] | ((UINT64)Rsdp[25] << 8) |
                 ((UINT64)Rsdp[26] << 16) | ((UINT64)Rsdp[27] << 24) |
                 ((UINT64)Rsdp[28] << 32) | ((UINT64)Rsdp[29] << 40) |
                 ((UINT64)Rsdp[30] << 48) | ((UINT64)Rsdp[31] << 56));
      }
      Print (L"\n");
    }

    /* --- 3. XSDT + chaque table installee + checksums --- */
    if (Xsdt == NULL) {
      Print (L"  XSDT : ABSENT\n");
    } else {
      XLen = (UINT32)Xsdt[4] | ((UINT32)Xsdt[5] << 8) |
             ((UINT32)Xsdt[6] << 16) | ((UINT32)Xsdt[7] << 24);
      Sum = 0;
      for (Ki = 0; Ki < XLen; Ki++) {
        Sum += Xsdt[Ki];
      }
      XCount = (XLen > 36) ? ((XLen - 36) / 8) : 0;
      Print (L"  XSDT @%p len=%d ent=%d cksum=%s\n",
             Xsdt, XLen, XCount, ((Sum & 0xFF) == 0) ? L"OK" : L"BAD");
      for (Xe = 0; Xe < XCount; Xe++) {
        T = (UINT8 *)(UINTN)(
              (UINT64)Xsdt[36 + (Xe * 8)] | ((UINT64)Xsdt[37 + (Xe * 8)] << 8) |
              ((UINT64)Xsdt[38 + (Xe * 8)] << 16) | ((UINT64)Xsdt[39 + (Xe * 8)] << 24) |
              ((UINT64)Xsdt[40 + (Xe * 8)] << 32) | ((UINT64)Xsdt[41 + (Xe * 8)] << 40) |
              ((UINT64)Xsdt[42 + (Xe * 8)] << 48) | ((UINT64)Xsdt[43 + (Xe * 8)] << 56));
        if (T == NULL) {
          continue;
        }
        TL = (UINT32)T[4] | ((UINT32)T[5] << 8) |
             ((UINT32)T[6] << 16) | ((UINT32)T[7] << 24);
        if (TL == 0) {
          continue;
        }
        TSum = 0;
        for (Ki = 0; Ki < TL; Ki++) {
          TSum += T[Ki];
        }
        for (Ki = 0; Ki < 4; Ki++) {
          Sig[Ki]  = (CHAR8)T[Ki];
          SigW[Ki] = (CHAR16)T[Ki];
        }
        Sig[4] = 0;
        SigW[4] = 0;
        (VOID)Sig;
        Print (L"   %s %d o cksum=%s", SigW, TL, ((TSum & 0xFF) == 0) ? L"OK" : L"BAD");
        if ((T[0] == 'F') && (T[1] == 'A') && (T[2] == 'C') && (T[3] == 'P')) {
          UINT32  Flags, ArmBoot;
          UINT64  Xd;

          Flags = (UINT32)T[112] | ((UINT32)T[113] << 8) |
                  ((UINT32)T[114] << 16) | ((UINT32)T[115] << 24);
          ArmBoot = (UINT32)T[129] | ((UINT32)T[130] << 8);
          Xd = (UINT64)T[140] | ((UINT64)T[141] << 8) | ((UINT64)T[142] << 16) |
               ((UINT64)T[143] << 24) | ((UINT64)T[144] << 32) | ((UINT64)T[145] << 40) |
               ((UINT64)T[146] << 48) | ((UINT64)T[147] << 56);
          Print (L" HWRED=%d PSCI=%d XDsdt=%lx",
                 (INT32)((Flags >> 20) & 1), (INT32)(ArmBoot & 3), (UINT64)Xd);
          if (Xd != 0) {
            UINT8   *Dds = (UINT8 *)(UINTN)Xd;
            UINT32  DL, DS;

            DL = (UINT32)Dds[4] | ((UINT32)Dds[5] << 8) |
                 ((UINT32)Dds[6] << 16) | ((UINT32)Dds[7] << 24);
            DS = 0;
            for (Ki = 0; Ki < DL; Ki++) {
              DS += Dds[Ki];
            }
            Print (L" (DSDT %d o cksum=%s)", DL, ((DS & 0xFF) == 0) ? L"OK" : L"BAD");
          }
        }
        if ((T[0] == 'A') && (T[1] == 'P') && (T[2] == 'I') && (T[3] == 'C')) {
          /* structures MADT : GICC (0x0B) et GICD (0x0C) */
          Nstruct = 0;
          for (Offs = 44; (Offs + 2) < TL; Offs += TLen2) {
            TType = T[Offs];
            TLen2 = (UINT32)T[Offs + 1];   /* Length = 1 octet (spec GICC/GICD) */
            if (TLen2 < 4) {
              break;
            }
            if (TType == 0x0B) {
              UINT32  Uid, Ppv, GicUid;
              UINT64  Pkd, Phb, Mp;

              Uid  = (UINT32)T[Offs + 8] | ((UINT32)T[Offs + 9] << 8) |
                     ((UINT32)T[Offs + 10] << 16) | ((UINT32)T[Offs + 11] << 24);
              Ppv  = (UINT32)T[Offs + 16] | ((UINT32)T[Offs + 17] << 8) |
                     ((UINT32)T[Offs + 18] << 16) | ((UINT32)T[Offs + 19] << 24);
              Pkd  = (UINT64)T[Offs + 24] | ((UINT64)T[Offs + 25] << 8) |
                     ((UINT64)T[Offs + 26] << 16) | ((UINT64)T[Offs + 27] << 24) |
                     ((UINT64)T[Offs + 28] << 32) | ((UINT64)T[Offs + 29] << 40) |
                     ((UINT64)T[Offs + 30] << 48) | ((UINT64)T[Offs + 31] << 56);
              Phb  = (UINT64)T[Offs + 32] | ((UINT64)T[Offs + 33] << 8) |
                     ((UINT64)T[Offs + 34] << 16) | ((UINT64)T[Offs + 35] << 24) |
                     ((UINT64)T[Offs + 36] << 32) | ((UINT64)T[Offs + 37] << 40) |
                     ((UINT64)T[Offs + 38] << 48) | ((UINT64)T[Offs + 39] << 56);
              Mp   = (UINT64)T[Offs + 68] | ((UINT64)T[Offs + 69] << 8) |
                     ((UINT64)T[Offs + 70] << 16) | ((UINT64)T[Offs + 71] << 24) |
                     ((UINT64)T[Offs + 72] << 32) | ((UINT64)T[Offs + 73] << 40) |
                     ((UINT64)T[Offs + 74] << 48) | ((UINT64)T[Offs + 75] << 56);
              GicUid = (UINT32)T[Offs + 4] | ((UINT32)T[Offs + 5] << 8) |
                       ((UINT32)T[Offs + 6] << 16) | ((UINT32)T[Offs + 7] << 24);
              Print (L"\n    GICC#%d UID=%d GICID=%d park=v%d mpidr=%lx base=%lx",
                     Nstruct, Uid, GicUid, Ppv, (UINT64)Mp, Phb);
              if ((UINT32)(Mp & 0xFF) == (Mpidr & 0xFF)) {
                Print (L" <== MOI");
              }
              Nstruct++;
            } else if (TType == 0x0C) {
              UINT32  Gid, Ver;
              UINT64  Pb;

              Gid = (UINT32)T[Offs + 4] | ((UINT32)T[Offs + 5] << 8) |
                    ((UINT32)T[Offs + 6] << 16) | ((UINT32)T[Offs + 7] << 24);
              Pb  = (UINT64)T[Offs + 8] | ((UINT64)T[Offs + 9] << 8) |
                    ((UINT64)T[Offs + 10] << 16) | ((UINT64)T[Offs + 11] << 24) |
                    ((UINT64)T[Offs + 12] << 32) | ((UINT64)T[Offs + 13] << 40) |
                    ((UINT64)T[Offs + 14] << 48) | ((UINT64)T[Offs + 15] << 56);
              Ver = (UINT32)T[Offs + 20];
              Print (L"\n    GICD id=%d base=%lx v=%d", Gid, Pb, Ver);
            }
          }
          if (Nstruct == 0) {
            Print (L" (aucun GICC !)");
          }
        }
        Print (L"\n");
      }
    }
  }
  StepDone (L"STEP 15BIS");

  /* ---------------- STEP 15TER : TIMER PPI27 (3 niveaux) + CP14 (v5) ----------------
     v5 diagnostique pur (arbitrage Claude+ChatGPT 13/12) : aucune modification
     du comportement de boot. La sonde PPI 27 restaure TOUT l'etat touche
     (CNTV_CTL, CNTV_CVAL, CNTKCTL, ISENABLER0, IPRIORITYR6, GICC_PMR, IGROUPR0,
     CPSR) et journalise l'etat avant/apres. CP14 : lectures seules, gardee,
     pre-marquee. */
  StepStart (L"STEP 15TER PPI27+CP14");
  {
    #define V5_GICD 0x10481000u
    #define V5_GICC 0x10482000u
    /* ---- A. sonde PPI 27 : timer virtuel, IRQ masquees, restauration complete ---- */
    {
      UINT32  Cpsr0, Ctl0, Kctl0, Pmr0, En0, Grp0, Prio6, Ctlr;
      UINT64  Cval0;
      UINT32  CvLo0, CvHi0, CvLo1, CvHi1, Tval, CtlArme, CtlLu, Pend, Hp, Iar;
      UINT32  IarIter, IntrN;
      UINT64  Cv0 = 0, Cv1 = 0, CvDelta;
      UINT32  Grp1, En1;
      BOOLEAN Niv1, Niv2, Niv3;
      UINTN   S;

      /* ---- sauvegarde COMPLETE avant test ---- */
      __asm__ volatile ("mrs %0, cpsr" : "=r" (Cpsr0));
      __asm__ volatile ("mrc p15,0,%0,c14,c3,1" : "=r" (Ctl0));            /* CNTV_CTL */
      {
        UINT32  Lo, Hi;
        __asm__ volatile ("mrrc p15,3,%0,%1,c14" : "=r" (Lo), "=r" (Hi));
        Cval0 = ((UINT64)Hi << 32) | Lo;                                    /* CNTV_CVAL opc1=3 (opc1=4 = CNTVOFF, HYP seulement -> Undef PL1) */
      }
      __asm__ volatile ("mrc p15,0,%0,c14,c1,0" : "=r" (Kctl0));           /* CNTKCTL */
      Prio6 = MmioRead32 (V5_GICD + 0x418u);                                /* IPRIORITYR6 (INTID 24-31) */
      Pmr0  = MmioRead32 (V5_GICC + 0x04u);                                 /* GICC_PMR */
      En0   = MmioRead32 (V5_GICD + 0x100u);                                 /* ISENABLER0 */
      Grp0  = MmioRead32 (V5_GICD + 0x80u);                                 /* IGROUPR0 */
      Ctlr  = MmioRead32 (V5_GICC + 0x00u);                                 /* GICC_CTLR (lecture) */

      for (S = 0; S < 8; S++) {
        UINT64  V;
        switch (S) {
          case 0: V = Ctl0;  break;
          case 1: V = Cval0; break;
          case 2: V = Kctl0; break;
          case 3: V = Prio6; break;
          case 4: V = Pmr0;  break;
          case 5: V = En0;   break;
          case 6: V = Grp0;  break;
          default: V = Cpsr0; break;
        }
        DjLogV5 (DJ_T_PPI_STATE, ((UINT32)S << 8) | 0u, V);                  /* phase 0 = avant */
      }

      /* ---- fenetre de test : IRQ/FIQ masques ---- */
      __asm__ volatile ("cpsid if");

      /* NIVEAU 1 : le compteur virtuel CNTVCT avance-t-il ? (mrrc p15,1 — map opc1 : CNTPCT=0, CNTVCT=1, CNTP_CVAL=2, CNTV_CVAL=3, CNTVOFF=4=HYP) */
      do {
        __asm__ volatile ("mrrc p15,1,%0,%1,c14" : "=r" (CvLo0), "=r" (CvHi0));
        __asm__ volatile ("mrrc p15,1,%0,%1,c14" : "=r" (CvLo1), "=r" (CvHi1));
      } while ((CvLo0 != CvLo1) || (CvHi0 != CvHi1));
      Cv0 = ((UINT64)CvHi0 << 32) | CvLo0;
      MicroSecondDelay (50000);                                             /* 50 ms borne */
      do {
        __asm__ volatile ("mrrc p15,1,%0,%1,c14" : "=r" (CvLo0), "=r" (CvHi0));
        __asm__ volatile ("mrrc p15,1,%0,%1,c14" : "=r" (CvLo1), "=r" (CvHi1));
      } while ((CvLo0 != CvLo1) || (CvHi0 != CvHi1));
      Cv1 = ((UINT64)CvHi0 << 32) | CvLo0;
      CvDelta = Cv1 - Cv0;
      Niv1 = (CvDelta > 100u);                                              /* ~1.2M attendus a 24 MHz */

      /* NIVEAU 2 : le timer expire-t-il (CNTV_CTL.ISTATUS) ? */
      Tval = 96000u;                                                        /* 4 ms @ 24 MHz */
      __asm__ volatile ("mcr p15,0,%0,c14,c3,0" : : "r" (Tval));             /* CNTV_TVAL */
      CtlArme = 1u;                                                         /* ENABLE, non masque */
      __asm__ volatile ("mcr p15,0,%0,c14,c3,1" : : "r" (CtlArme));         /* CNTV_CTL */
      MicroSecondDelay (20000);                                             /* 20 ms >> 4 ms */
      __asm__ volatile ("mrc p15,0,%0,c14,c3,1" : "=r" (CtlLu));
      Niv2 = ((CtlLu & 4u) != 0u);                                          /* ISTATUS */

      /* NIVEAU 3 : l'interruption est-elle DELIVREE au CPU non securise ?
         (PMR passe a 0xFF pour un test deterministe, restaure ensuite) */
      MmioWrite32 (V5_GICC + 0x04u, 0xFFu);
      MmioWrite32 (V5_GICD + 0x100u, (1u << 27));                           /* ISENABLER0 : set-only bit27 */
      En1 = MmioRead32 (V5_GICD + 0x100u);
      Grp1 = MmioRead32 (V5_GICD + 0x80u);                                   /* IGROUPR0 : LECTURE SEULE (a, bloquant ; jamais d'ecriture : config securite intouchable) */
      Pend = MmioRead32 (V5_GICD + 0x200u);                                 /* ISPENDR0 (indicatif seul) */
      Hp   = MmioRead32 (V5_GICC + 0x18u);                                   /* HPPIR */
      /* B3 relecture : IAR acquitte l'IRQ de plus haute priorite QUELLE QU'ELLE
         SOIT. Toute intrusion (ex. tick MCT UEFI, INTID 55) doit recevoir son
         EOI, sinon le timer UEFI meurt et la tablette gele apres 15TER.
         Boucle bornee : EOI systematique de tout INTID != 1023, journal de
         chaque iteration, arret sur 27 (verdict rendu) ou 1023 (spurious). */
      Niv3 = FALSE;
      IntrN = 0;
      for (IarIter = 0; IarIter < 8u; IarIter++) {
        Iar = MmioRead32 (V5_GICC + 0x0Cu);                                 /* IAR : acknowledge */
        DjLogV5 (DJ_T_PPI_IAR, ((Iar & 0x3FFu) | (IarIter << 12)), 0);       /* chaque INTID, chaque iteration */
        if ((Iar & 0x3FFu) == 1023u) {
          break;                                                            /* spurious : rien a faire */
        }
        MmioWrite32 (V5_GICC + 0x10u, Iar);                                 /* EOI SYSTEMATIQUE (intrus inclus) */
        if ((Iar & 0x3FFu) == 27u) {
          Niv3 = TRUE;
          break;                                                            /* 27 delivre : verdict rendu */
        }
        IntrN++;                                                            /* intrusion acquite et passe */
      }

      /* ---- restauration complete (exigence ChatGPT 13/12) ---- */
      {
        UINT32  Z = 0u;
        __asm__ volatile ("mcr p15,0,%0,c14,c3,1" : : "r" (Z));            /* CNTV_CTL = 0 */
      }
      if ((En0 & (1u << 27)) == 0u) {
        MmioWrite32 (V5_GICD + 0x180u, (1u << 27));                         /* ICENABLER0 : bit27 inactif au depart */
      }
      {
        UINT32  Lo = (UINT32)Cval0, Hi = (UINT32)(Cval0 >> 32);
        __asm__ volatile ("mcrr p15,3,%0,%1,c14" : : "r" (Lo), "r" (Hi));   /* CNTV_CVAL restaure (opc1=3) */
      }
      __asm__ volatile ("mcr p15,0,%0,c14,c3,1" : : "r" (Ctl0));            /* CNTV_CTL restaure */
      __asm__ volatile ("mcr p15,0,%0,c14,c1,0" : : "r" (Kctl0));           /* CNTKCTL */
      MmioWrite32 (V5_GICC + 0x04u, Pmr0);                                  /* PMR */
      MmioWrite32 (V5_GICD + 0x418u, Prio6);                                /* IPRIORITYR6 */
      __asm__ volatile ("msr cpsr_c, %0" : : "r" (Cpsr0));                 /* I/F restaurés */

      /* ---- journalisation ---- */
      DjLogV5 (DJ_T_PPI_CVCT, (UINT32)(CvDelta >> 32), CvDelta);            /* niveau 1 */
      DjLogV5 (DJ_T_PPI_GGRP, Grp0, ((UINT64)Grp1 << 32) | Grp0);           /* IGROUPR0 lecture seule (a) */
      DjLogV5 (DJ_T_PPI_ENAB, En0, ((UINT64)En1 << 32) | En0);
      DjLogV5 (DJ_T_PPI_TSTAT, CtlLu, ((UINT64)CtlArme << 32) | Tval);      /* niveau 2 */
      DjLogV5 (DJ_T_PPI_PEND, Pend, ((UINT64)Hp << 32) | Pend);
      DjLogV5 (DJ_T_PPI_IAR, Iar,
               ((UINT64)(UINT32)(Niv1 ? 4u : 0u) |
                (UINT32)(Niv2 ? 2u : 0u) | (UINT32)(Niv3 ? 1u : 0u)));      /* niveau 3 + verdict binaire */

      for (S = 0; S < 8; S++) {                                             /* phase 1 = apres */
        UINT64  V;
        UINT32  CtlA, KctlA, PmrA, EnA, GrpA, Prio6A, CpsrA;
        __asm__ volatile ("mrc p15,0,%0,c14,c3,1" : "=r" (CtlA));
        __asm__ volatile ("mrc p15,0,%0,c14,c1,0" : "=r" (KctlA));
        PmrA = MmioRead32 (V5_GICC + 0x04u);
        EnA = MmioRead32 (V5_GICD + 0x100u);
        GrpA = MmioRead32 (V5_GICD + 0x80u);
        Prio6A = MmioRead32 (V5_GICD + 0x418u);
        __asm__ volatile ("mrs %0, cpsr" : "=r" (CpsrA));
        switch (S) {
          case 0: V = CtlA;   break;
          case 1: V = Cval0;  break;   /* CVAL restaure (relu non fait : MRC 64 strict inutile) */
          case 2: V = KctlA;  break;
          case 3: V = Prio6A; break;
          case 4: V = PmrA;   break;
          case 5: V = EnA;    break;
          case 6: V = GrpA;   break;
          default: V = CpsrA; break;
        }
        DjLogV5 (DJ_T_PPI_STATE, ((UINT32)S << 8) | 1u, V);
      }

      /* ---- affichage ---- */
      Print (L"  --- sonde PPI 27 (timer virtuel, restauration complete) ---\n");
      Print (L"  N1 CNTVCT delta(50ms)=%lu -> %a\n", CvDelta, Niv1 ? L"AVANCE" : L"FIGE");
      Print (L"  N2 CNTV_CTL apres 20ms=0x%08x (ISTATUS=%d) -> %a\n",
             CtlLu, (CtlLu >> 2) & 1, Niv2 ? L"EXPIRE" : L"PAS EXPIRE");
      Print (L"  N3 IAR=0x%08x (INTID=%d, %d iteration(s), %d intrusion(s) EOI) HPPIR=0x%08x ISPENDR0=0x%08x -> %a\n",
             Iar, Iar & 0x3FF, IarIter + 1, IntrN, Hp, Pend,
             Niv3 ? L"DELIVRE" : L"NON DELIVRE");
      Print (L"  GICC_CTLR=0x%08x PMR(avant)=0x%02x IGROUPR0(rd)=%08x/%08x ISENABLER0=%08x/%08x\n",
             Ctlr, Pmr0 & 0xFF, Grp0, Grp1, En0, En1);
      Print (L"  VERDICT PPI27 : N1=%d N2=%d N3=%d -> %a\n",
             Niv1, Niv2, Niv3,
             (Niv1 && Niv2 && Niv3) ? L"UTILISABLE (3 niveaux OK)"
                                    : L"NON UTILISABLE (voir niveaux)");

      /* ---- fin de sonde PPI27 : record DEDIE, dernier ecrit du bloc
           (exigence ChatGPT : un gel eventuel en CP14 ne doit pas perdre
           le verdict PPI27 ; Arg = N1|N2<<1|N3<<2 + IntrN<<8, Data = IAR) ---- */
      DjLogV5 (DJ_T_PPI_DONE,
               ((UINT32)(Niv1 ? 1u : 0u) | (UINT32)(Niv2 ? 2u : 0u) |
                (UINT32)(Niv3 ? 4u : 0u) | (IntrN << 8)),
               Iar);
    }

    /* ---- B. ID_DFR0 (v5B) : le chemin DBGPRSR de ntoskrnl depend de Data[3:0]==4 ----
       Claude (RE ntoskrnl 0x4b9100/0x4eba20) : le noyau lit OSLSR, deverrouille par
       OSLAR=0 si OS Lock pose (legal), puis ne lit DBGPRSR que si ID_DFR0[3:0]==4.
       L'A15 est en debug v7.1 (DBGDIDR=0x3515F023 mesure) => attendu != 4 => chemin SAUTE. */
    {
      UINT32  Dfr0;

      __asm__ volatile ("mrc p15,0,%0,c0,c1,2" : "=r" (Dfr0));            /* ID_DFR0 */
      DjLogV5 (DJ_T_SYS_DFR0, Dfr0, 0);
      Print (L"  ID_DFR0=0x%08x (debug field=%d, attendu != 4) -> chemin DBGPRSR %a\n",
             Dfr0, Dfr0 & 0xF,
             ((Dfr0 & 0xFu) == 4u) ? L"PRIS (v7)" : L"SAUTE (v7.1)");
    }

    /* ---- B. sonde CP14 : lectures seules, gardee, pre-marquee ---- */
    {
      STATIC CONST CHAR8  Names[14][10] = {
        "DBGDIDR", "DSCRint", "DSCRext", "OSLSR",
        "OSDLR",   "PRCR",    "PRSR",    "CLAIMSET",
        "CLAIMCLR", "AUTHSTAT", "BVR0",   "BCR0",
        "WVR0",    "WCR0"
      };
      UINT32  Res[32];      /* [0..13] valeurs, [16..29] flags */
      UINT32  SavedVbar, CpsrC, I;
      UINT32  NReadOk = 0, NExc = 0;

      ZeroMem (Res, sizeof (Res));
      __asm__ volatile ("mrc p15,0,%0,c12,c0,0" : "=r" (SavedVbar));
      __asm__ volatile ("mrs %0, cpsr" : "=r" (CpsrC));
      __asm__ volatile ("cpsid if");

      Print (L"  --- sonde CP14 (lectures seules, sous garde d'exception) ---\n");
      for (I = 0; I < 14; I++) {
        DjLogV5 (DJ_T_CP14_TRY, ((UINT32)I << 8) | 0u, 0);    /* PRE-MARQUE avant l'acces */
        __asm__ volatile ("mcr p15,0,%0,c12,c0,0" : :
                          "r" ((UINT32)(UINTN)&V5Cp14Vectors));
        __asm__ volatile ("isb sy" ::: "memory");
        V5Cp14ProbeAsm (Res, I);
        __asm__ volatile ("mcr p15,0,%0,c12,c0,0" : : "r" (SavedVbar));
        __asm__ volatile ("isb sy" ::: "memory");
        DjLogV5 (DJ_T_CP14_RES, ((UINT32)I << 8) | Res[16 + I], Res[I]);

        if (Res[16 + I] == 0u) {
          BOOLEAN Incoherent;
          NReadOk++;
          /* issue 3 mecanique (jugee definitive par l'analyse) : ID/etat a 0 ou
             0xFFFFFFFF = incoherent ; BVR/WVR peuvent legitement valoir 0 */
          Incoherent = ((I < 10u) && ((Res[I] == 0u) || (Res[I] == 0xFFFFFFFFu)));
          Print (L"  CP14[%02d] %a = 0x%08x  LECTURE OK%s\n",
                 I, Names[I], Res[I], Incoherent ? L" (VALEUR INCOHERENTE ?)" : L"");
        } else {
          NExc++;
          Print (L"  CP14[%02d] %a = EXCEPTION (undef/abort)\n", I, Names[I]);
        }
      }
      __asm__ volatile ("msr cpsr_c, %0" : : "r" (CpsrC));
      Print (L"  CP14 total : %d lectures OK, %d exceptions\n", NReadOk, NExc);
    }
  }
  StepDone (L"STEP 15TER");

  /* ---------------- STEP 16 : lancement controle de Windows RT 8.1 ---------------- */
  StepStart (L"STEP 16 LAUNCH");
  {
    CONST CHAR16              *Targets[] = {
      L"\\EFI\\Microsoft\\Boot\\bootarm.efi",
      L"\\EFI\\Boot\\bootarm.efi",
      NULL
    };
    EFI_DEVICE_PATH_PROTOCOL  *Dp;
    EFI_HANDLE                 Image = NULL;
    EFI_STATUS                 LdSt = EFI_NOT_FOUND;
    EFI_STATUS                 SiSt = EFI_NOT_STARTED;
    UINTN                      S, T;
    BOOLEAN                    Found = FALSE;
    volatile DJ_HEADER       *Hj = (volatile DJ_HEADER *)(UINTN)DJ_BASE;

    /* GO tao 09/12 : si le snapshot du run precedent n'est PAS sauvegarde,
       AUCUN lancement automatique — le snapshot reste EN RAM, une touche
       re-tente ConnectAll+export. Priorite absolue : ne jamais lancer un
       test tant que les donnees du precedent ne sont pas sauvegardees.
       Pas de watchdog arme tant que le lancement est bloque (la RAM et
       son snapshot ne doivent pas etre detruits). */
    /* v6N (tao 13/12) : plus jamais de blocage ici, on lance Windows meme si
       l export du journal a echoue. */
    if (!ExportOk) {
      Print (L"  (export du journal precedent echoue : on lance quand meme)\n");
    }
    if (FALSE) {
      Print (L"  *** LAUNCH BLOQUE : snapshot precedent NON sauvegarde ***\n");
      Print (L"  *** le snapshot RESTE EN RAM — aucun Windows ne sera lance ***\n");
      for (;;) {
        Print (L"  reessaie la carte (reinsertion) puis appuie une touche pour retenter l'export\n");
        while (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) != EFI_SUCCESS) {
          gBS->Stall (100000);
        }
        while (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) == EFI_SUCCESS) {
          ; /* purge residuelle */
        }
        DiagConnectAllOnce ();
        ExportOk = DiagExportSnapshot ();
        if (ExportOk) {
          Print (L"  *** EXPORT REUSSI — lancement a present autorise ***\n");
          break;
        }
      }
    }

    /* garde anti-relance persistee : UN SEUL lancement. Le flag survit aux
       resets SoC (journal DRAM) ; seul un arret complet (DRAM perdue)
       re-autorise un test. Objectif : apres le test, l'ecran du STEP 14
       reste affichable tranquillement, sans boucle de relance. */
    /* v6N (tao 13/12) : garde anti-relance desactivee (bloquait apres chaque
       Restart a l etape 17). */
    if (FALSE && (Hj->HdrMagic == DJ_HDR_MAGIC) && (Hj->LaunchBootSeq != 0u) &&
        (Hj->LaunchBootSeq < Hj->BootSeq))
    {
      Print (L"  LAUNCH DEJA EFFECTUE (boot %d) — pas de relance auto\n", Hj->LaunchBootSeq);
      Print (L"  eteindre completement (Power long) pour re-autoriser un test\n");
    }
    else
    {
    /* watchdog 180 s : si winload gele AVANT EBS, la machine reboote et
       le journal du run suivant montre RESET cold sans EBS_SIG */
    Status = gBS->SetWatchdogTimer (180, 0x10000, 0, NULL);
    Print (L"  watchdog 180 s arme : %r\n", Status);
    {
      EFI_TPL  Tpl = gBS->RaiseTPL (TPL_CALLBACK);
      DjWriteCrit (DJ_T_WDT, 180, (UINT64)(UINTN)Status);
      DjWriteCrit (DJ_T_LAUNCH, 0, 0);
      gBS->RestoreTPL (Tpl);
    }

    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (Status) || (Count == 0) || (Handles == NULL)) {
      Print (L"  aucun volume SFS -> lancement impossible\n");
    } else {
      for (S = 0; (S < Count) && !Found; S++) {
        if (EFI_ERROR (gBS->HandleProtocol (Handles[S], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
            EFI_ERROR (Fs->OpenVolume (Fs, &Root)))
        {
          continue;
        }
        for (T = 0; (Targets[T] != NULL) && !Found; T++) {
          if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Targets[T], EFI_FILE_MODE_READ, 0))) {
            continue;
          }
          File->Close (File);
          Found = TRUE;
          Print (L"  cible : %s\n", Targets[T]);

          Dp = FileDevicePath (Handles[S], (CHAR16 *)Targets[T]);
          if (Dp == NULL) {
            Print (L"  FileDevicePath echoue\n");
            break;
          }

          LdSt = gBS->LoadImage (TRUE, gImageHandle, Dp, NULL, 0, &Image);  /* chemin v2 : BootPolicy TRUE + parent = nous-memes */
          Print (L"  LoadImage -> %r\n", LdSt);
          if (EFI_ERROR (LdSt)) {
            break;
          }

          {
            EFI_TPL  TplF = gBS->RaiseTPL (TPL_CALLBACK);
            Hj->LaunchBootSeq = Hj->BootSeq;  /* garde persistee AVANT StartImage */
            gBS->RestoreTPL (TplF);
          }

          Print (L"  STARTIMAGE... (heartbeat 1 Hz en journal, watchdog 180 s)\n");
          SiSt = gBS->StartImage (Image, NULL, NULL);
          /* on ne revient ici que si Windows n'a pas garde la main */
          Print (L"  StartImage a rendu la main : %r\n", SiSt);
        }
        if (!Found) {
          Root->Close (Root);
        }
      }
      FreePool (Handles);
    }
    if (!Found) {
      Print (L"  bootarm.efi introuvable sur aucun volume\n");
    }
    }  /* fin else : lancement autorise */
  }
  StepDone (L"STEP 16");

  /* si on atteint cet ecran : le journal du run en cours se lit ci-dessous */
  {
    volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;
    volatile DJ_RECORD *R;
    UINT32              N, I, Shown = 0;

    if (H->HdrMagic == DJ_HDR_MAGIC) {
      N = (H->RecCount < DJ_MAX_RECORDS) ? H->RecCount : DJ_MAX_RECORDS;
      Print (L"  run en cours : %d recs, hb=%d — 10 derniers :\n", H->RecCount, H->HbCount);
      for (I = N; (I > 0) && (Shown < 10); I--) {
        R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)(I - 1u) * DJ_REC_SIZE);
        if (R->RecMagic != DJ_REC_MAGIC) {
          break;
        }
        Print (L"  #%04d hb=%04d %s arg=0x%08x\n", R->Seq, R->Hb, DjTypeName (R->Type), R->Arg);
        Shown++;
      }
    }
  }

  /* ---------------- STEP 17 : rearm explicite de la garde (optionnel) ---------------- */
  StepStart (L"STEP 17 REARM");
  Print (L"  appuie n'importe quelle touche sous 15 s pour EFFACER la garde :\n");
  Print (L"  le prochain reboot CHAUD (Power+VolDown) relancera le test.\n");
  Print (L"  (le journal et les donnees du run precedent sont PRESERVES)\n");
  {
    UINTN       Poll;
    BOOLEAN     Rearmed = FALSE;

    KeyCount = 0;
    /* purge les touches RESIDUELLES du buffer avant la fenetre : une touche
       appuyee avant STEP 17 (pendant le run ou le park) ne doit pas
       declencher le rearm — seules les NOUVELLES touches comptent. */
    while (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) == EFI_SUCCESS) {
      KeyCount++;
    }
    for (Poll = 0; Poll < 150u; Poll++) {
      if (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) == EFI_SUCCESS) {
        KeyCount++;
        Rearmed = TRUE;
        break;
      }
      gBS->Stall (100000);  /* 0,1 s */
    }
    if (Rearmed) {
      EFI_TPL             Tpl;
      volatile DJ_HEADER  *Hr = (volatile DJ_HEADER *)(UINTN)DJ_BASE;

      Tpl = gBS->RaiseTPL (TPL_CALLBACK);
      if (Hr->HdrMagic == DJ_HDR_MAGIC) {
        Hr->LaunchBootSeq = 0;  /* garde effacee : relance autorisee */
        __asm__ volatile ("dsb 0xF" ::: "memory");
      }
      gBS->RestoreTPL (Tpl);
      DjWriteCrit (DJ_T_REARM, 0, 0);
      Print (L"  GARDE EFFACEE — reboot chaud pour relancer le test\n");
    } else {
      Print (L"  aucune touche — garde intacte\n");
    }
  }
  StepDone (L"STEP 17");

  gBS->SetWatchdogTimer (0, 0, 0, NULL);  /* neutralise le watchdog : l'ecran final reste */
  while (TRUE) {
    gBS->Stall (1000000);
  }

  return EFI_SUCCESS;  /* inatteignable */
}
