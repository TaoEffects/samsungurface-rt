/** @file
 *  DiagTraceDxe — instrumentation du lancement de Windows RT 8.1 sur T700.
 *
 *  Journal persistant 0x9E000000 (voir Include/DiagJournal.h) + hooks
 *  transparents des boot services + heartbeat 1 Hz + snapshots FIMD/DSI
 *  passifs. Objectif : distinguer au boot suivant, sans ecran ni USB :
 *
 *    - bootmgr encore actif          -> HB continuent, pas de EBS_SIG
 *    - winload en cours              -> HB continuent, LD/SI appels visibles
 *    - ExitBootServices atteint      -> EBS_SIG, puis les HB s'arretent
 *    - retour d'erreur               -> SI_POST avec status, HB continuent
 *    - gel reel                      -> HB s'arretent brutalement, rien apres
 *    - reset (watchdog ou logiciel)  -> RESET <type> juste avant la fin
 *
 *  Hooks installes : LoadImage, StartImage, GetMemoryMap (compteur + erreurs
 *  seulement), ExitBootServices, SetWatchdogTimer, et ResetSystem (gRT —
 *  restaure au signal EBS pour laisser un runtime propre a Windows). Les CRC32 des deux tables sont recalculules a chaque
 *  modification, comme l'exige la spec UEFI.
 *
 *  Aucune allocation, aucune ecriture de peripherique : ce driver n'ecrit
 *  que dans le ring reserve et lit des registres.
 **/
#include <PiDxe.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Protocol/GraphicsOutput.h>
#include "../../Include/DiagJournal.h"
#include "../../Include/ReleaseTrace.h"

/* declarations avancees (DjkRtReset utilisee par le heartbeat) */
STATIC VOID EFIAPI DjkRtReset (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData
  );

/* ---------------- etat interne ---------------- */

STATIC EFI_EVENT mHbEvent  = NULL;
STATIC EFI_EVENT mEbsEvent = NULL;
STATIC EFI_EVENT mEbsFailEvent = NULL;
STATIC UINT32     mRtCrc32Orig = 0;
STATIC BOOLEAN  mEbsDone  = FALSE;

STATIC EFI_GET_MEMORY_MAP     mGetMemoryMap;
STATIC EFI_EXIT_BOOT_SERVICES mEbs;
STATIC EFI_IMAGE_LOAD         mLoadImage;
STATIC EFI_IMAGE_START        mStartImage;
STATIC EFI_RESET_SYSTEM      mRtReset;
STATIC EFI_SET_WATCHDOG_TIMER mSetWdt;

STATIC UINT32 mGmmCalls = 0;
STATIC UINT32 mLdCalls  = 0;
STATIC UINT32 mSiCalls  = 0;
STATIC UINT32 mEbsCalls = 0;
STATIC UINT32 mRstCalls = 0;

/* CRC32 d'une table de services (spec : champ a 0 pendant le calcul). */
STATIC
VOID
DjFixCrc (
  IN EFI_TABLE_HEADER  *Hdr
  )
{
  UINT32  Crc = 0;

  Hdr->CRC32 = 0;
  gBS->CalculateCrc32 ((UINT8 *)Hdr, (UINTN)Hdr->HeaderSize, &Crc);
  Hdr->CRC32 = Crc;
}

/* journalisation protegee contre le preemption par le heartbeat */
STATIC
VOID
DjLog (
  IN UINT32  Type,
  IN UINT32  Arg,
  IN UINT64  Data
  )
{
  EFI_TPL  Tpl;

  Tpl = gBS->RaiseTPL (TPL_CALLBACK);
  DjWrite (Type, Arg, Data);
  gBS->RestoreTPL (Tpl);
}

/* journalisation critique protegee : record + compagnon inverse */
STATIC
VOID
DjLogCrit (
  IN UINT32  Type,
  IN UINT32  Arg,
  IN UINT64  Data
  )
{
  EFI_TPL  Tpl;

  Tpl = gBS->RaiseTPL (TPL_CALLBACK);
  DjWriteCrit (Type, Arg, Data);
  gBS->RestoreTPL (Tpl);
}

STATIC
UINT64
DjCounters (
  VOID
  )
{
  return ((UINT64)mGmmCalls << 32) |
         ((UINT64)(mLdCalls  & 0xFFu) << 24) |
         ((UINT64)(mSiCalls  & 0xFFu) << 16) |
         ((UINT64)(mEbsCalls & 0xFFu) << 8)  |
         ((UINT64)(mRstCalls & 0xFFu));
}

/* ---------------- snapshots passifs FIMD1 / DSIM0 ---------------- */

STATIC
VOID
DjFimdSnap (
  VOID
  )
{
  UINT32  V0 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDCON0);
  UINT32  V1 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDCON1);
  UINT32  W0 = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_WINCON0);
  UINT32  SC = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_SHADOWCON);
  UINT32  TC = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_TRIGCON);
  UINT32  BA = MmioRead32 (DJ_FIMD1_BASE + DJ_FIMD_VIDW00ADD0B0);

  /* DSIM0 (0x145D0000) N'EST PAS MAPPE dans la table MMU plateforme
     (chagalllteMem.c ne couvre que FIMD1 0x14400000-0x144FFFFF) : la
     lecture provoquait un Data Abort au heartbeat #5 (v4 : PC 0x5BED9D28,
     base image 0x5BED8000, RVA 0x1D20, ldr r0=0x145D0000). AUCUNE lecture. */
  DjLog (DJ_T_FIMD_A, 0, ((UINT64)V1 << 32) | V0);
  DjLog (DJ_T_FIMD_B, 0, ((UINT64)SC << 32) | W0);
  DjLog (DJ_T_FIMD_C, 0, ((UINT64)BA << 32) | TC);
}

/* ---------------- v5B : sonde framebuffer au hook EBS — LECTURE SEULE STRICTE ----------------
   Arbitrage (b) Claude+ChatGPT 15/12 : le firmware ne doit PLUS écrire dans le
   framebuffer après la remise de contrôle à l'application de boot. Les bandes
   couleur du v5A sont SUPPRIMÉES ; la sonde garde : mode GOP, base, stride,
   comptages non-noirs avant/après clean set/way, présence carte mémoire,
   snapshot FIMD. Contenu pré-EBS (console UEFI native) : photographiable.
   Arbitrage final Claude+ChatGPT 13/12 : PAS de patch hal en RAM (rejeté :
   modification de code post-vérification d'intégrité), PAS de GTDT (sans
   fréquence non nulle, le HAL échoue avec 0xC0000182 — RE 0x80020ad8).
   Le v5 ne change AUCUN comportement de boot. Au hook EBS (boot services
   vivants, avant le vrai EBS) :
   - mode GOP, base, stride journalisés ;
   - VIDCON0/WINCON0/TRIGCON/VIDW00ADD0B0 (lecture passive existante) ;
   - comptage pixels non noirs en vue SANS CACHE (mapping UEFI = vue DMA)
     avant/après clean complet D-cache par set/way ;
   - présence de 0x67000000 dans la carte mémoire finale ;
   - v5B : LECTURE SEULE STRICTE, AUCUNE écriture FB (arbitrage (b)) ;
     l'observable au handoff = dernier contenu console UEFI figé, remplacé
     si un bugcheck s'affiche enfin. */

STATIC UINT8 mMmBuf[0x4000];   /* carte mémoire pour la sonde LOAD_STATUS (scan GetMemoryMap) */
STATIC volatile UINT8 mEbsPhase = 0;   /* v5C-fix2 : TRUE dès l'entrée du hook EBS — heartbeat réduit (arbitrage ChatGPT C) */

/* v5C : motifs de la sonde LOAD_STATUS (LECTURE SEULE — aucune écriture mémoire winload) */
STATIC CONST UINT8 mExtStr16[] = {
  /* UTF-16LE "VEN_SAMS&DEV_5420" (17 caractères, 34 octets) — noms de clés fmt3/fmt4 */
  0x56,0x00,0x45,0x00,0x4E,0x00,0x5F,0x00,0x53,0x00,0x41,0x00,0x4D,0x00,0x53,0x00,
  0x26,0x00,0x44,0x00,0x45,0x00,0x56,0x00,0x5F,0x00,0x35,0x00,0x34,0x00,0x32,0x00,
  0x30,0x00
};
STATIC CONST UINT8 mExtSig16[] = {
  /* .text RVA 0x1500 de halextvirt.dll rev2 (sha 2e9847bacaac…) — fenêtre SANS
     relocation (relocations les plus proches : 0x14C6 et 0x1562), unique vs
     hal.dll/ntoskrnl/kdcom/bootvid/winload/bootmgr/FVMAIN v5B+v4i, unique dans
     la DLL. Match => image chargée à (adresse - 0x1500). */
  0xF5,0xD1,0x20,0x23,0x8C,0xF8,0x5B,0x30,0x0C,0xF1,0x5C,0x07,0x1C,0x23,0x21,0xFA
};
STATIC CONST UINT8 mExtName16[] = {
  /* UTF-16LE "halextvirt.dll" (14 caractères, 28 octets, casse ruche) — nom de
     fichier copié par winload dans l'entrée extension ([E+0x20], 0x40ad1a).
     Autres occurrences attendues : sous-chaîne de la valeur complète copiée
     ([E+0x1C]) et des valeurs de ruche (indices). */
  0x68,0x00,0x61,0x00,0x6C,0x00,0x65,0x00,0x78,0x00,0x74,0x00,0x76,0x00,0x69,0x00,
  0x72,0x00,0x74,0x00,0x2E,0x00,0x64,0x00,0x6C,0x00,0x6C,0x00
};
STATIC CONST UINT8 mExtSrPrefix16[] = {
  /* UTF-16LE "\SystemRoot\" (12 caractères, 24 octets) — début attendu de la
     valeur complète copiée pointée par [E+0x1C]. */
  0x5C,0x00,0x53,0x00,0x79,0x00,0x73,0x00,0x74,0x00,0x65,0x00,0x6D,0x00,0x52,0x00,
  0x6F,0x00,0x6F,0x00,0x74,0x00,0x5C,0x00
};
#define EXT_SKIP_DESC_BYTES  0x2000000u   /* descripteurs > 32 MiB sautés (ramdisk boot.wim ~215 MiB en LoaderData épuiserait tout plafond) — relecture Claude */
#define EXT_MAX_STR  8u
#define EXT_MAX_NAME 64u  /* v5C-fix4 : plafond atteint au run fix3 (8/8, aucun b0) — relecture Claude */
#define EXT_MAX_SIG  4u
#define EXT_MAX_PTR  8u





/* v5C — sonde LOAD_STATUS (GO ChatGPT 13/12, 5 conditions).
   Lecture seule stricte ; uniquement régions allouées EfiLoaderCode/EfiLoaderData ;
   la chaîne seule ne prouve rien : candidats entrée validés par chaîne de pointeurs
   (UNICODE_STRING +0x18/+0x1C pointant l'occurrence) + flags de cohérence ;
   statut (entry+0x14) et base image (entry+0x8) journalisés BRUTS ;
   AUCUNE écriture dans la mémoire scannée. */
STATIC
UINT32
DjExtU32 (
  IN UINTN  Addr
  )
{
  CONST UINT8  *B = (CONST UINT8 *)Addr;
  return (UINT32)B[0] | ((UINT32)B[1] << 8) | ((UINT32)B[2] << 16) | ((UINT32)B[3] << 24);
}

STATIC
UINT64
DjExtQword (
  IN UINTN  Addr
  )
{
  CONST UINT8  *B = (CONST UINT8 *)Addr;
  UINT64        Q = 0;
  INTN          K;
  for (K = 7; K >= 0; K--) {
    Q = (Q << 8) | (UINT64)B[K];
  }
  return Q;
}

STATIC
BOOLEAN
DjExtInLoader (
  IN CONST EFI_MEMORY_DESCRIPTOR  *Map,
  IN UINTN                         MapSize,
  IN UINTN                         DescSize,
  IN UINTN                         Addr
  )
{
  CONST EFI_MEMORY_DESCRIPTOR  *D = Map;
  for ( ; (CONST UINT8 *)D < ((CONST UINT8 *)Map + MapSize);
        D = (CONST EFI_MEMORY_DESCRIPTOR *)((CONST UINT8 *)D + DescSize))
  {
    if ((D->Type != EfiLoaderCode) && (D->Type != EfiLoaderData)) {
      continue;
    }
    if ((Addr >= (UINTN)D->PhysicalStart) &&
        (Addr < ((UINTN)D->PhysicalStart + EFI_PAGES_TO_SIZE ((UINTN)D->NumberOfPages))))
    {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
VOID
__attribute__ ((unused))   /* v5F : plus appelee (voir DjkEbs) */
DjV5ExtScan (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Desc;
  EFI_STATUS               St;
  UINTN                    MapSize = sizeof (mMmBuf);
  UINTN                    MapKey, DescSize;
  UINT32                   DescVer;
  EFI_TPL                  Tpl;
  UINTN                    StrHits[EXT_MAX_STR];
  UINTN                    NStr = 0;
  UINTN                    NameHits[EXT_MAX_NAME];
  UINTN                    NName = 0;
  UINTN                    SigHits[EXT_MAX_SIG];
  UINTN                    NSig = 0;
  UINTN                    PtrHits[EXT_MAX_PTR];
  UINTN                    NPtr = 0;
  UINTN                    NEnt = 0;
  UINT64                   Scanned = 0;
  UINTN                    I, J, Off, K;
  UINTN                    Start, Len, E;
  CONST UINT8             *Base;
  UINT32                   V, Flink, Blink;
  UINT32                   Flags;

  DjLogCrit (DJ_T_EXT_GMM, 0, 0);   /* v5C-fix3 : marqueur PRE — HORS section critique (observable) */
  /* v5C-fix3 (arbitrage Claude) : section critique MINIMALE autour du seul
     GetMemoryMap, en TPL_CALLBACK (suffit contre le heartbeat, event de même
     niveau non dispatché ; DjLogCrit imbriqué au même TPL reste légal ;
     AUCUN DjLog à l'intérieur de la section — les marqueurs restent
     observables même en cas de gel). */
  Tpl = gBS->RaiseTPL (TPL_CALLBACK);
  St = mGetMemoryMap (&MapSize, (EFI_MEMORY_DESCRIPTOR *)mMmBuf, &MapKey, &DescSize, &DescVer);
  gBS->RestoreTPL (Tpl);
  DjLogCrit (DJ_T_EXT_GMM, (UINT32)St,
             ((UINT64)(UINT32)MapSize << 32) | (UINT32)DescSize);   /* v5C-fix3 : statut + MapSize + DescSize APRES le blx — hors section */
  if (EFI_ERROR (St)) {
    DjLogCrit (DJ_T_EXT_SCAN, 0xFFFFFFFEu, 0);
    return;
  }
  if ((MapSize == 0) || (MapSize > sizeof (mMmBuf)) ||
      (DescSize < sizeof (EFI_MEMORY_DESCRIPTOR)) ||
      ((MapSize % DescSize) != 0))
  {
    /* v5C-fix3 (arbitrage Claude + audit ChatGPT D) : bornes strictes avant
       toute itération — MapSize multiple de DescSize inclus */
    DjLogCrit (DJ_T_EXT_SCAN, 0xFFFFFFFDu,
               ((UINT64)(UINT32)DescSize << 32) | (UINT32)MapSize);
    return;
  }

  /* passe 1 : occurrences chaîne UTF-16 + signature .text, regions Loader seules */
  Desc = (EFI_MEMORY_DESCRIPTOR *)mMmBuf;
  for ( ; (UINT8 *)Desc < (mMmBuf + MapSize);
        Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Desc + DescSize))
  {
    if ((Desc->Type != EfiLoaderCode) && (Desc->Type != EfiLoaderData)) {
      continue;
    }
    Start = (UINTN)Desc->PhysicalStart;
    Len   = EFI_PAGES_TO_SIZE ((UINTN)Desc->NumberOfPages);
    if (Len > EXT_SKIP_DESC_BYTES) {
      continue;   /* ramdisk WIM etc. : sauté — allocations utiles de winload < 32 MiB */
    }
    Scanned += Len;
    if (Len < sizeof (mExtStr16)) {
      continue;
    }
    Base = (CONST UINT8 *)Start;
    for (Off = 0; (Off + sizeof (mExtStr16) <= Len) && (NStr < EXT_MAX_STR); Off += 2) {
      if ((Base[Off] == mExtStr16[0]) &&
          (CompareMem (Base + Off, mExtStr16, sizeof (mExtStr16)) == 0))
      {
        StrHits[NStr] = Start + Off;
        NStr++;
      }
    }
    if (Len >= sizeof (mExtSig16)) {
      for (Off = 0; (Off + sizeof (mExtSig16) <= Len) && (NSig < EXT_MAX_SIG); Off += 2) {
        if ((Base[Off] == mExtSig16[0]) &&
            (CompareMem (Base + Off, mExtSig16, sizeof (mExtSig16)) == 0))
        {
          SigHits[NSig] = Start + Off;
          NSig++;
        }
      }
    }
    if (Len >= sizeof (mExtName16)) {
      for (Off = 0; (Off + sizeof (mExtName16) <= Len) && (NName < EXT_MAX_NAME); Off += 2) {
        if ((Base[Off] == mExtName16[0]) &&
            (CompareMem (Base + Off, mExtName16, sizeof (mExtName16)) == 0))
        {
          NameHits[NName] = Start + Off;
          NName++;
        }
      }
    }
  }

  /* contexte de chaque occurrence : adresse + [A-0x20, A) + [A, A+0x10) */
  for (I = 0; I < NStr; I++) {
    DjLogCrit (DJ_T_EXT_STR, (UINT32)I, (UINT64)StrHits[I]);
    if (((StrHits[I] & 0xFFFu) >= 0x20u)) {
      for (K = 0; K < 4; K++) {
        DjLogCrit (DJ_T_EXT_PRE, (UINT32)((I << 8) | K), DjExtQword (StrHits[I] - 0x20u + K * 8u));
      }
    }
    if (((StrHits[I] & 0xFFFu) + 0x10u) <= 0x1000u) {
      for (K = 0; K < 2; K++) {
        DjLogCrit (DJ_T_EXT_POST, (UINT32)((I << 8) | K), DjExtQword (StrHits[I] + K * 8u));
      }
    }
  }
  for (I = 0; I < NSig; I++) {
    DjLogCrit (DJ_T_EXT_SIG, (UINT32)I, (UINT64)SigHits[I]);
  }
  for (I = 0; I < NName; I++) {
    DjLogCrit (DJ_T_EXT_NAME, (UINT32)I, (UINT64)NameHits[I]);
  }

  /* passe 2 : pointeurs vers les occurrences (Buffer des UNICODE_STRING) */
  if (NStr > 0) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)mMmBuf;
    for ( ; (UINT8 *)Desc < (mMmBuf + MapSize);
          Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Desc + DescSize))
    {
      if ((Desc->Type != EfiLoaderCode) && (Desc->Type != EfiLoaderData)) {
        continue;
      }
      Start = (UINTN)Desc->PhysicalStart;
      Len   = EFI_PAGES_TO_SIZE ((UINTN)Desc->NumberOfPages);
      if (Len > EXT_SKIP_DESC_BYTES) {
        continue;
      }
      if (Len < 4) {
        continue;
      }
      Base = (CONST UINT8 *)Start;
      for (Off = 0; (Off + 4 <= Len) && (NPtr < EXT_MAX_PTR); Off += 2) {
        V = DjExtU32 (Start + Off);
        for (J = 0; J < NStr; J++) {
          if (V == (UINT32)StrHits[J]) {
            PtrHits[NPtr] = Start + Off;
            NPtr++;
            break;
          }
        }
      }
    }
  }
  for (I = 0; I < NPtr; I++) {
    DjLogCrit (DJ_T_EXT_PTR, (UINT32)(I), (UINT64)PtrHits[I]);
  }

  /* passe 3 (modèle CORRIGÉ, relecture Claude : 0x40ac90-0x40ade0) : l'entrée
     extension winload = en-tête 0x20 o puis deux PWSTR DANS la même allocation —
     [E+0x18] = E+0x20 : copie du NOM DE FICHIER ("halextvirt.dll", 0x40ad1a) ;
     [E+0x1C] : copie de la VALEUR COMPLÈTE ("\SystemRoot\…", 0x40ad2a). [E+0x14]
     = statut BlImgLoadImage, initialisé à 0xC0000001 AVANT l'appel (0x40ae20) ;
     [E+0x8] = base image (0 par défaut) ; [E+0]/[E+4] = LIST_ENTRY ctx+0x74+0x858 ;
     [E+0xC]/[E+0x10] = tête de liste interne auto-référente. Candidat E =
     (hit "halextvirt.dll") - 0x20. */
  for (I = 0; I < NName; I++) {
    E = NameHits[I] - 0x20u;
    Flags = 0;
    if (DjExtInLoader ((CONST EFI_MEMORY_DESCRIPTOR *)mMmBuf, MapSize, DescSize, E)) {
      Flags |= 0x40u;   /* b6 : E dans loader */
    }
    V = DjExtU32 (E + 0x18u);
    if (V == (UINT32)(E + 0x20u)) {
      Flags |= 0x01u;   /* b0 : PWSTR nom de fichier == E+0x20 */
    }
    V = DjExtU32 (E + 0x1Cu);
    if ((V >= (UINT32)(E + 0x20u)) && (V < (UINT32)(E + 0x100u))) {
      Flags |= 0x02u;   /* b1 : PWSTR valeur complète dans [E+0x20, E+0x100) */
      if (CompareMem ((CONST VOID *)(UINTN)V, mExtSrPrefix16, sizeof (mExtSrPrefix16)) == 0) {
        Flags |= 0x04u;   /* b2 : la valeur copiée commence par "\SystemRoot\" */
      }
    }
    if (DjExtU32 (E + 0xCu) == (UINT32)(E + 0xCu)) {
      Flags |= 0x08u;   /* b3 : tête de liste interne auto-référente */
    }
    Flink = DjExtU32 (E);
    Blink = DjExtU32 (E + 4u);
    if ((Flink != 0) && DjExtInLoader ((CONST EFI_MEMORY_DESCRIPTOR *)mMmBuf, MapSize, DescSize, (UINTN)Flink)) {
      Flags |= 0x10u;   /* b4 */
    }
    if ((Blink != 0) && DjExtInLoader ((CONST EFI_MEMORY_DESCRIPTOR *)mMmBuf, MapSize, DescSize, (UINTN)Blink)) {
      Flags |= 0x20u;   /* b5 */
    }
    /* v5C-fix4 (consigne Claude post-run fix3) : ne journaliser ENT/EDMP/STA
       QUE pour les candidats passant b0 (PWSTR nom == E+0x20) — sans filtre,
       64 hits x 6 records noieraient le ring. Flags reste calcule integralement
       et EXT_NAME reste journalise pour chaque hit. NEnt ne compte plus que
       les candidats LOGGES (cles EDMP coherentes). */
    if ((Flags & 0x01u) != 0) {
      DjLogCrit (DJ_T_EXT_ENT, Flags, (UINT64)E);
      if (((E & 0xFFFu) + 0x20u) <= 0x1000u) {
        for (K = 0; K < 4; K++) {
          DjLogCrit (DJ_T_EXT_EDMP, (UINT32)((NEnt << 8) | K), DjExtQword (E + K * 8u));
        }
      }
      /* BRUT, sans interprétation : statut entry+0x14 (0xC0000001 = appel jamais
         fait), base image entry+0x8, flink entry+0 */
      DjLogCrit (DJ_T_EXT_STA,
                 DjExtU32 (E + 0x14u),
                 ((UINT64)DjExtU32 (E + 0x8u) << 32) | DjExtU32 (E));
      NEnt++;
    }
  }

  /* résumé TOUJOURS écrit : prouve que le scan a tourné */
  DjLogCrit (DJ_T_EXT_SCAN,
             ((UINT32)NStr << 16) | ((UINT32)NName << 8) | (UINT32)NSig,
             ((UINT64)NPtr << 48) | ((UINT64)NEnt << 32) | ((UINT64)(UINT32)(UINTN)Scanned));
}


/* ---------------- evenements ---------------- */

/* Heartbeat 1 Hz : progression + compteurs + snapshot FIMD/DSI tous les 5 HB.
   Meurt avec les boot services : son arret est observable. */
STATIC
VOID
EFIAPI
DjHbNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;

  if (H->HdrMagic != DJ_HDR_MAGIC) {
    return;
  }

  H->HbCount++;
  DjLog (DJ_T_HB, H->HbCount, DjCounters ());
  if (mEbsPhase) {
    return;   /* v5C-fix2 : phase EBS — log seul, pas de FIMD, pas de re-hook gRT */
  }
  if ((H->HbCount % 5u) == 0u) {
    DjFimdSnap ();
  }

  /* re-hooke gRT->ResetSystem si un driver runtime l'a reinstalle */
  if ((gRT->ResetSystem != DjkRtReset) && (gRT->ResetSystem != mRtReset)) {
    mRtReset = gRT->ResetSystem;
    mRtCrc32Orig = gRT->Hdr.CRC32;  /* CRC de la table reinstallee */
    gRT->ResetSystem = DjkRtReset;
    DjFixCrc (&gRT->Hdr);
  }
}

/* Signal EBS : marqueur formel + restauration du runtime d'origine.
   Le trampoline vit en memoire DXE : il doit disparaitre avant que
   Windows n'utilise les services runtime. */
STATIC
VOID
EFIAPI
DjEbsNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mEbsDone) {
    return;
  }

  mEbsDone = TRUE;
  DjWriteCrit (DJ_T_EBS_SIG, 0, DjCounters ());
  /* restauration spec-clean : AUCUN appel boot service ici ; le CRC
     original (sauvegarde au hook) remet la table a l'identique. */
  if ((mRtReset != NULL) && (gRT->ResetSystem == DjkRtReset)) {
    gRT->ResetSystem = mRtReset;
    gRT->Hdr.CRC32 = mRtCrc32Orig;
  }
}

/* ---------------- hooks transparents (memes signatures exactes) ---------------- */

STATIC
EFI_STATUS
EFIAPI
DjkGetMemoryMap (
  IN OUT UINTN                 *MemoryMapSize,
  IN OUT EFI_MEMORY_DESCRIPTOR *MemoryMap,
  OUT    UINTN                 *MapKey,
  OUT    UINTN                 *DescriptorSize,
  OUT    UINT32                *DescriptorVersion
  )
{
  EFI_STATUS  Status;

  mGmmCalls++;
  Status = mGetMemoryMap (MemoryMapSize, MemoryMap, MapKey, DescriptorSize, DescriptorVersion);
  if (EFI_ERROR (Status)) {
    DjLogCrit (DJ_T_GMM_FAIL, (UINT32)Status, 0);
  } else if (mEbsCalls > 0) {
    /* boucle retry de winload autour d'EBS : MapKey + taille de carte.
       Aucun risque de flood : uniquement APRES le premier EBS_CALL. */
    DjLogCrit (DJ_T_GMM_KEY,
           (MapKey != NULL) ? (UINT32)*MapKey : 0u,
           ((UINT64)(UINT32)*MemoryMapSize << 32) | (UINT64)mGmmCalls);
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
DjkLoadImage (
  IN  BOOLEAN                         BootPolicy,
  IN  EFI_HANDLE                      ParentImageHandle,
  IN  EFI_DEVICE_PATH_PROTOCOL        *DevicePath,
  IN  VOID                            *SourceBuffer,
  IN  UINTN                            SourceSize,
  OUT EFI_HANDLE                       *Image
  )
{
  EFI_STATUS  Status;

  mLdCalls++;
  DjLog (DJ_T_LD_PRE, 0, 0);
  Status = mLoadImage (BootPolicy, ParentImageHandle, DevicePath, SourceBuffer, SourceSize, Image);
  DjLogCrit (DJ_T_LD_POST, (UINT32)Status, 0);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
DjkStartImage (
  IN  EFI_HANDLE  ImageHandle,
  OUT UINTN       *ExitDataSize,
  OUT CHAR16      **ExitData
  )
{
  EFI_STATUS  Status;

  mSiCalls++;
  DjLog (DJ_T_SI_PRE, 0, 0);
  Status = mStartImage (ImageHandle, ExitDataSize, ExitData);
  DjLogCrit (DJ_T_SI_POST, (UINT32)Status, 0);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
DjkEbs (
  IN EFI_HANDLE  ImageHandle,
  IN UINTN       MapKey
  )
{
  EFI_STATUS  Status;

  mEbsCalls++;
  DjLogCrit (DJ_T_EBS_CALL, (UINT32)MapKey, 0);
  mEbsPhase = TRUE;   /* v5C-fix2 : heartbeat réduit pour le reste du boot */
  /* v5C-fix3 (NO-GO relecture Claude) : plus de section critique englobante ici
     — elle ferait échouer ASSERT(OldTpl <= NewTpl) dans les DjLogCrit imbriqués
     (RaiseTPL(TPL_CALLBACK) sous TPL_NOTIFY), deadloop DEBUG garanti. La sonde
     FB reste retirée du chemin EBS (GOP v5B conservé). La protection TPL est
     minimale et vit DANS DjV5ExtScan, autour du seul GetMemoryMap. */
  /* v5F (12/12/2026) : sonde ExtScan RETIREE du chemin EBS — gel reproductible
     apres le marqueur EXT_GMM PRE (DJ b1 et b5, fix4). halextvirt est prouve
     charge, la sonde ne sert plus. Seul changement vs fix4. */
  /* DjV5ExtScan (); */
  Status = mEbs (ImageHandle, MapKey);
  /* Statut retourne par ExitBootServices : EFI_INVALID_PARAMETER = MapKey
     perime ; EFI_SUCCESS = handoff complet. Apres un succes, gBS est ZERO :
     DjWrite brut uniquement (aucun gBS->x). Apres un echec, boot services
     vivants : protection TPL normale. */
  if (Status == EFI_SUCCESS) {
    DjWriteCrit (DJ_T_EBS_RET, 0, DjCounters ());
  } else {
    DjLogCrit (DJ_T_EBS_RET, (UINT32)Status, 0);
  }
  return Status;
}

/* gRT->ResetSystem : c'est par la que passe le watchdog EDK2 (EfiResetCold). */
STATIC
VOID
EFIAPI
DjkRtReset (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData
  )
{
  mRstCalls++;
  DjWriteCrit (DJ_T_RESET, (UINT32)ResetType, ((UINT64)(UINT32)ResetStatus << 32) | 0x10000u);
  mRtReset (ResetType, ResetStatus, DataSize, ResetData);
}

STATIC
EFI_STATUS
EFIAPI
DjkSetWdt (
  IN UINTN   TimeoutSeconds,
  IN UINT64  WatchdogCode,
  IN UINTN   DataSize,
  IN CHAR16  *WatchdogData
  )
{
  EFI_STATUS  Status;

  Status = mSetWdt (TimeoutSeconds, WatchdogCode, DataSize, WatchdogData);
  DjLogCrit (DJ_T_WDT, (UINT32)TimeoutSeconds, (UINT64)(UINTN)Status);
  return Status;
}

/* Groupe EBS_FAILED : signale UNIQUEMENT si le controle MapKey echoue
   (CoreExitBootServices, etape 3). Preuve directe de l'echec cote
   firmware, independante du statut retourne a winload. */
STATIC
VOID
EFIAPI
DjEbsFailNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  DjWriteCrit (DJ_T_EBS_FAIL, 0, DjCounters ());
}

/* snapshot journal : copie brute pre-init, exportee vers microSD (GO v4g) */
STATIC EFI_GUID      gEfiDiagJournalSnapshotProtocolGuid = EFI_DIAG_JOURNAL_SNAPSHOT_PROTOCOL_GUID;
STATIC VOID          *mSnapRaw = NULL;
STATIC DJ_SNAPSHOT   mSnap;
STATIC EFI_HANDLE    mSnapHandle = NULL;

/* ---------------- entree ---------------- */

STATIC
EFI_STATUS
EFIAPI
StartTrace (
  IN BOOLEAN Diagnostic
  )
{
  volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;
  EFI_STATUS           Status;

  /* capture BRUTE du journal AVANT toute modification (precaution GPT-6.2) :
     etat post-reset exact, copiee en RAM puis exportee par DiagSeq (GO v4g).
     La copie ne modifie pas la source. */
  mSnapRaw = NULL;
  ZeroMem (&mSnap, sizeof (mSnap));
  if (Diagnostic && !EFI_ERROR (gBS->AllocatePool (EfiBootServicesData, DJ_SNAP_SIZE, &mSnapRaw)) &&
      (mSnapRaw != NULL))
  {
    CopyMem (mSnapRaw, (VOID *)(UINTN)DJ_BASE, DJ_SNAP_SIZE);
    mSnap.Magic            = DJ_SNAP_MAGIC;
    mSnap.Size             = DJ_SNAP_SIZE;
    mSnap.BootSeqAtCapture = H->BootSeq;   /* lecture post-copie, source intacte */
    mSnap.Reserved         = 0;
    mSnap.Data             = mSnapRaw;
    gBS->InstallProtocolInterface (
           &mSnapHandle,
           &gEfiDiagJournalSnapshotProtocolGuid,
           EFI_NATIVE_INTERFACE,
           &mSnap
           );
  }

  /* header : continuation (reset chaud) ou init vierge */
  if (H->HdrMagic == DJ_HDR_MAGIC) {
    H->PrevBootSeq  = H->BootSeq;
    H->PrevRecCount = H->RecCount;
    H->PrevHbCount  = H->HbCount;
    H->BootSeq     += 1u;
    H->HbCount      = 0;
  } else {
    SetMem ((VOID *)(UINTN)DJ_BASE, DJ_RING_SIZE, 0);
    H->HdrMagic    = DJ_HDR_MAGIC;
    H->BootSeq     = 1u;
    H->RecCount    = 0;
    H->HbCount     = 0;
    H->PrevBootSeq = 0;
    H->PrevRecCount = 0;
    H->PrevHbCount = 0;
  }

  H->BuildId  = DJ_BUILD_ID_V5C;
  H->Rsvd[0]  = 0;   /* v5 : armement effacé à chaque boot (jamais de stale arm) */
  H->SigCheck = DJ_SIG_MAGIC;  /* ecrit en DERNIER : sa presence demontre la persistance */
  __asm__ volatile ("dsb 0xF" ::: "memory");

  /* hooks gBS */
  mGetMemoryMap = gBS->GetMemoryMap;
  mEbs          = gBS->ExitBootServices;
  mLoadImage    = gBS->LoadImage;
  mStartImage   = gBS->StartImage;
  mSetWdt       = gBS->SetWatchdogTimer;
  gBS->ExitBootServices = DjkEbs;
  if (Diagnostic) {
    gBS->GetMemoryMap     = DjkGetMemoryMap;
    gBS->LoadImage        = DjkLoadImage;
    gBS->StartImage       = DjkStartImage;
    gBS->SetWatchdogTimer = DjkSetWdt;
  }
  DjFixCrc (&gBS->Hdr);

  /* hook gRT->ResetSystem (watchdog) — restaure au signal EBS */
  mRtReset = gRT->ResetSystem;
  mRtCrc32Orig = gRT->Hdr.CRC32;  /* CRC de la table ORIGINALE, restaure au signal EBS */
  /* Do not hook runtime until restoration is guaranteed. */
  Status = gBS->CreateEvent (
                 EVT_SIGNAL_EXIT_BOOT_SERVICES,
                 TPL_NOTIFY,
                 DjEbsNotify,
                 NULL,
                 &mEbsEvent
                 );
  if (EFI_ERROR (Status)) {
    mEbsEvent = NULL;
    DjWrite (DJ_T_DRV, (UINT32)Status, 0);
    return Status;
  }
  gRT->ResetSystem = DjkRtReset;
  DjFixCrc (&gRT->Hdr);

  /* groupe EBS_FAILED (echec MapKey) */
  Status = gBS->CreateEventEx (
                 EVT_NOTIFY_SIGNAL,
                 TPL_NOTIFY,
                 DjEbsFailNotify,
                 NULL,
                 &gEventExitBootServicesFailedGuid,
                 &mEbsFailEvent
                 );
  if (EFI_ERROR (Status)) {
    mEbsFailEvent = NULL;
  }

  if (!Diagnostic) {
    DjWrite (DJ_T_DRV, 0, 0);
    return EFI_SUCCESS;
  }

  /* heartbeat 1 Hz (10000000 * 100 ns) */
  Status = gBS->CreateEvent (
                 EVT_TIMER | EVT_NOTIFY_SIGNAL,
                 TPL_CALLBACK,
                 DjHbNotify,
                 NULL,
                 &mHbEvent
                 );
  if (!EFI_ERROR (Status)) {
    gBS->SetTimer (mHbEvent, TimerPeriodic, 10000000);
  }

  DjWrite (DJ_T_DRV, 0, 0);
  return EFI_SUCCESS;
}

STATIC EFI_GUID       mReleaseTraceGuid = RELEASE_TRACE_GUID;
STATIC RELEASE_TRACE  mReleaseTrace = { StartTrace };

EFI_STATUS
EFIAPI
DiagTraceDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  // BDS calls Start once after the keypad has been connected.
  return gBS->InstallProtocolInterface (
                &ImageHandle, &mReleaseTraceGuid, EFI_NATIVE_INTERFACE, &mReleaseTrace
                );
}
