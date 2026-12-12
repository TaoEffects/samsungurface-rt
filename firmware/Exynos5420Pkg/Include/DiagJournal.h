/** @file
 *  DiagJournal.h — journal diagnostique persistant a 0x9E000000.
 *
 *  Le bloc 512 KiB (0x9E000000 - 0x9E07FFFF) est reserve des la PEI et mappe
 *  UNCACHED_UNBUFFERED dans la table MMU (chagalllteMem.c) : les ecritures
 *  volatile tombent directement en DRAM, sans maintenance de cache, et le
 *  contenu survit aux resets SoC (DRAM non coupee). Un header + des
 *  enregistrements de taille fixe y sont apposes par DiagTraceDxe (producteur,
 *  DXE) et DiagSeq (lecteur + marqueurs).
 *
 *  CE FICHIER EST PARTAGE — ne pas changer le layout sans mettre a jour
 *  DiagTraceDxe et DiagSeq.
 **/
#ifndef __DIAG_JOURNAL_H__
#define __DIAG_JOURNAL_H__

#ifndef STATIC_INLINE
#define STATIC_INLINE  static
#endif

#define DJ_BASE         0x9E000000u
#define DJ_RING_SIZE    0x00080000u   /* 512 KiB */
#define DJ_SNAP_SIZE    (DJ_RING_SIZE + 0x1000u)  /* v5C : snapshot exporte etendu +4 KiB — couvre le stub Park.S a 0x9E080000 (zone mailboxes deja mappee uncached, chagalllteMem.c:344). Le RING (records, borne 0x7FE00) reste a 512 KiB. */
#define DJ_HDR_SIZE     64u
#define DJ_REC_SIZE     32u
#define DJ_MAX_RECORDS  ((0x7FE00u - DJ_HDR_SIZE) / DJ_REC_SIZE)  /* 16362 : ring borne a 0x7FE00 (bloc de phases elargi) */

#define DJ_HDR_MAGIC    0x314A5244u    /* "DRJ1" little-endian */
#define DJ_INV_MAGIC    (~0x31434552u)  /* compagnon inverse : ~REC1 = 0xCEBCBAAD */
#define DJ_BUILD_ID_V4E 0x56344500u     /* 'v4E' — historique (v4f l'utilisait par omission) */
#define DJ_BUILD_ID_V4G 0x56344700u     /* 'v4G' — build courant (BuildId corrige, GO export) */
#define DJ_REC_MAGIC    0x31434552u    /* "REC1" little-endian */
#define DJ_SIG_MAGIC    0x600DF00Du    /* signature de persistance ecrite en fin d'init header */

/* Bloc de phases EBS — FIXE, independant du ring (256 o reserves en fin de
   region) : magic + bootseq + 9 slots de 16 o {type, arg, hb, ringseq}.
   Slots 0..6 = EBS_P1..P7 (types 0x20..0x26), 7 = MCT_IN, 8 = MCT_OUT. */
#define DJ_PHASE_BASE   (DJ_BASE + 0x7FE00u)   /* bloc elargi 512 o */
#define DJ_PHASE_MAGIC  0x48504A44u    /* "DJPH" */
#define DJ_PHASE_SLOTS  9u
/* Layout v4f : [0]=magic [1]=bootseq [2]=~magic [3]=~bootseq ;
   slot K (32 o) a 0x10 + K*32 : primaire {type,arg,hb,ring} puis
   copie INVERSEE {~type,~arg,~hb,~ring}. Integrite : A == ~B si sain ;
   reconstruction d'une perte 1->0 : A | ~B. */

#pragma pack (1)
typedef struct {
  UINT32  HdrMagic;      /* DJ_HDR_MAGIC si init */
  UINT32  BootSeq;       /* incremente a chaque boot ou le magic est vu */
  UINT32  RecCount;      /* nombre global d'enregistrements apposes (cumulatif) */
  UINT32  HbCount;       /* heartbeats du boot EN COURS */
  UINT32  PrevBootSeq;   /* boot_seq du boot precedent */
  UINT32  PrevRecCount;  /* RecCount a la fin du boot precedent (plafond du scan) */
  UINT32  PrevHbCount;   /* heartbeats du boot precedent */
  UINT32  SigCheck;      /* DJ_SIG_MAGIC : presence au boot suivant = preuve de persistance */
  UINT32  LaunchBootSeq; /* boot_seq du lancement RT 8.1 (garde anti-relance ; 0 = jamais lance) */
  UINT32  BuildId;       /* ID du build qui a ecrit en dernier (DJ_BUILD_ID_*) */
  UINT32  Rsvd[6];       /* v5 : Rsvd[0] efface a l'entree DiagTraceDxe chaque boot (reserve, aucune semantique) */
} DJ_HEADER;             /* 64 octets */

typedef struct {
  UINT32  RecMagic;      /* DJ_REC_MAGIC */
  UINT32  Seq;           /* 1..n (global) */
  UINT32  BootSeq;
  UINT32  Hb;            /* heartbeat courant au moment de l'ecriture */
  UINT32  Type;
  UINT32  Arg;
  UINT64  Data;
} DJ_RECORD;             /* 32 octets */
#pragma pack ()

/* types d'enregistrement */
#define DJ_T_HB         0x01u  /* Data = [31:0] gmm_calls | [39:32] loads [47:40] starts [55:48] ebs [63:56] resets */
#define DJ_T_GMM_FAIL   0x02u  /* Arg = EFI_STATUS d'erreur de GetMemoryMap */
#define DJ_T_EBS_CALL   0x03u  /* Arg = MapKey (bits bas) — tentative d'ExitBootServices */
#define DJ_T_EBS_SIG    0x04u  /* evenement EVT_SIGNAL_EXIT_BOOT_SERVICES passe = EBS EFFECTIF */
#define DJ_T_RESET      0x05u  /* Arg = type 0=cold 1=warm 2=shutdown 3=platform */
#define DJ_T_LD_PRE     0x06u  /* LoadImage appele */
#define DJ_T_LD_POST    0x07u  /* Arg = status LoadImage */
#define DJ_T_SI_PRE     0x08u  /* StartImage appele */
#define DJ_T_SI_POST    0x09u  /* Arg = status StartImage (rendu la main) */
#define DJ_T_FIMD_A     0x0Au  /* Data = VIDCON0 | VIDCON1<<32 */
#define DJ_T_FIMD_B     0x0Bu  /* Data = WINCON0 | SHADOWCON<<32 */
#define DJ_T_FIMD_C     0x0Cu  /* Data = TRIGCON | VIDW00ADD0B0<<32 */
#define DJ_T_DSIM       0x0Du  /* Data = DSIM_CONFIG | DSIM_STATUS<<32 */
#define DJ_T_DRV        0x0Eu  /* DiagTraceDxe demarre */
#define DJ_T_STEP       0x10u  /* Arg = numero d'etape DiagSeq */
#define DJ_T_LAUNCH     0x11u  /* lancement controle RT 8.1 */
#define DJ_T_WDT        0x12u  /* Arg = secondes, Data = status SetWatchdogTimer */
#define DJ_T_EBS_RET    0x13u  /* Arg = statut RETOURNE par ExitBootServices */
#define DJ_T_EBS_FAIL   0x14u  /* groupe EBS_FAILED signale (echec MapKey) */
#define DJ_T_GMM_KEY    0x15u  /* Arg = MapKey (32 bits bas), Data = taille carte ; apres le 1er EBS_CALL */
#define DJ_T_REARM      0x16u  /* garde anti-relance effacee depuis DiagSeq */
/* Callback MctTimerDxe (ecrivain brut MctTimerDxe.c) */
#define DJ_T_EBS_P1     0x20u  /* entree CoreExitBootServices */
#define DJ_T_EBS_P2     0x21u  /* avant SetTimerPeriod(0) */
#define DJ_T_EBS_P3     0x22u  /* apres SetTimerPeriod, avant MapKey */
#define DJ_T_EBS_P4     0x23u  /* apres CoreTerminateMemoryMap ; Arg = statut */
#define DJ_T_EBS_P5     0x24u  /* avant signal groupe EBS ; Arg=1 = chemin ECHEC */
#define DJ_T_EBS_P6     0x25u  /* apres tous les notifies du groupe EBS */
#define DJ_T_EBS_P7     0x26u  /* avant retour final (gBS NULL) */
#define DJ_T_MCT_IN     0x27u  /* entree MctTimerExitBootServices */
#define DJ_T_MCT_OUT    0x28u  /* sortie (apres MctComparatorStop) */
/* v5 (scope FINAL validé Claude+ChatGPT 13/12 : DIAGNOSTIQUE PUR — le patch
   hal en RAM est REJETÉ en arbitrage (modification de code post-vérification
   d'intégrité, PatchGuard non démontré), la GTDT n'est pas publiée (sans
   fréquence non nulle elle ne débloque rien — RE hal.dll 0x80020ad8). Le v5
   ne change AUCUN comportement de boot : sondes + restauration + MADT mono.)

   v5 : sonde framebuffer au hook EBS — vue UNCACHED (mapping UEFI) = vue DMA,
   avant/apres clean complet D-cache par set/way ; le motif visuel connu est
   dessine+nettoye APRES les comptages (observable par l'oeil pendant l'ecran
   noir : present = EBS atteint + pipeline FIMD vivant + noyau muet). */
#define DJ_T_FB_MODE    0x2Cu  /* Data = FrameBufferBase<<32 | stride ; Arg = (H<<16)|V */
#define DJ_T_FB_PRE     0x2Du  /* Arg = pixels non noirs AVANT clean complet ; Data = taille balayee */
#define DJ_T_FB_POST    0x2Eu  /* Arg = pixels non noirs APRES clean complet */
#define DJ_T_FB_MMIO    0x2Fu  /* Arg = type du descripteur couvrant 0x67000000 dans la carte memoire finale (0xFFFFFFFF = absent) ; Data = (PhysStart<<32)|length */
/* v5 : sonde PPI 27 (arbitrage GPT H1 : TROIS niveaux distincts) */
#define DJ_T_PPI_CVCT   0x30u  /* niveau 1 : delta CNTVCT sur delai borne (compteur virtuel avance ?) */
#define DJ_T_PPI_GGRP   0x31u  /* Data = IGROUPR0 avant | apres essai d'ecriture bit27 */
#define DJ_T_PPI_ENAB   0x32u  /* Data = ISENABLER0 avant | apres */
#define DJ_T_PPI_TSTAT  0x33u  /* niveau 2 : Data = CNTV_CTL apres armement | TVAL arme */
#define DJ_T_PPI_PEND   0x34u  /* Data = ISPENDR0 | HPPIR<<32 (indicatif SEUL, non discriminant) */
#define DJ_T_PPI_IAR    0x35u  /* niveau 3 : Arg = IAR brut ; Data = verdict (27 delivre / 0x3FF spurious / autre) */
/* v5 : sonde CP14 (arbitrage GPT H2 : chaque acces pre-marque AVANT execution
   -> un hang materiel se localise au registre pres dans le journal ; le
   gestionnaire Undef/Abort ne protege PAS du hang, seul le pre-marquage localise) */
#define DJ_T_CP14_TRY   0x36u  /* Arg = (index_reg<<8) | sens (0=lecture) — AVANT l'acces */
#define DJ_T_CP14_RES   0x37u  /* Arg = (index_reg<<8) | flag (0=ok, 1=exception) ; Data = valeur lue */
/* v5 : sonde PPI27 — etat timer/GIC avant/apres test (restauration exigee :
   aucun etat ne doit fuiter vers le boot suivant — ChatGPT 13/12) */
#define DJ_T_PPI_DONE  0x38u
#define DJ_T_SYS_DFR0  0x39u  /* ID_DFR0 (mrc p15,0,c0,c1,2) : Data = valeur, Arg = 0.
                                  Champ debug = Data[3:0] ; ==4 => ntoskrnl lit DBGPRSR
                                  (chemin v7) ; A15 = v7.1 => chemin attendu SAUTE. */  /* Arg = N1|N2<<1|N3<<2 + IntrN<<8 ; Data = dernier IAR.
                                  Ecrit a la FIN de la sonde PPI27, AVANT la sonde CP14 :
                                  un gel en CP14 ne doit pas perdre le verdict PPI27. */
#define DJ_T_PPI_STATE  0x3Au  /* Arg = (tag<<8)|phase(0=avant,1=apres) ; Data = valeur
                                 tags : 0=CNTV_CTL 1=CNTV_CVAL 2=CNTKCTL 3=IPRIORITYR6
                                 4=GICC_PMR 5=ISENABLER0 6=IGROUPR0 7=CPSR */
/* v5C : sonde LOAD_STATUS (hook EBS, LECTURE SEULE, arbitrage ChatGPT GO du
   13/12). Scan des regions EfiLoaderCode/EfiLoaderData UNIQUEMENT (condition 1).
   But : retrouver (a) les occurrences UTF-16 "VEN_SAMS&DEV_5420" (cles fmt3/fmt4
   construites par winload + copies de la ruche chargee), (b) l'entree winload qui
   les reference (RE Claude : alloc 0x40ad06, UNICODE_STRING a +0x18/+0x1C dont
   Buffer pointe la chaine ; entree : +0x8 = base image, +0x14 = statut
   BlImgLoadImage — 0x40add0/0x40ade0), (c) la signature .text de halextvirt.dll
   rev2 (image presente en memoire => chemin resolu). */
#define DJ_T_EXT_SCAN  0x3Bu  /* TOUJOURS ecrit en fin de sonde (preuve d'execution du scan).
                                 Arg = (n_str<<16)|(n_name<<8)|n_sig ; 0xFFFFFFFE = GetMemoryMap KO.
                                 Data = (n_ptr<<48)|(n_ent<<32)|(bytes_scanned & 0xFFFFFFFF). */
#define DJ_T_EXT_STR   0x3Cu  /* par occurrence de chaine : Arg = index ; Data = adresse du debut. */
#define DJ_T_EXT_PRE   0x3Du  /* par occurrence : dump [A-0x20, A) — 4 records (Arg = (i<<8)|k,
                                 Data = qword). qword = 0 si A en debut de page (garde). */
#define DJ_T_EXT_POST  0x3Eu  /* par occurrence : dump [A, A+0x10) — 2 records, distingue fmt3
                                 "&REV_0000" de fmt4 (Arg = (i<<8)|k, Data = qword). */
#define DJ_T_EXT_SIG   0x3Fu  /* par occurrence de sig16 : Arg = index ; Data = adresse
                                 (image_base = adresse - 0x1500). */
#define DJ_T_EXT_PTR   0x40u  /* par pointeur P tel que *(UINT32*)P == adresse d'une occurrence
                                 (Buffer des UNICODE_STRING) : Arg = (i_str<<16)|j ; Data = P. */
#define DJ_T_EXT_ENT   0x41u  /* par candidat entree E (= hit "halextvirt.dll" - 0x20, modele
                                 corrige RE 0x40ac90-0x40ade0) : Arg = flags — b0 *(E+0x18)==E+0x20
                                 (PWSTR nom de fichier), b1 *(E+0x1C) dans [E+0x20,E+0x100)
                                 (PWSTR valeur complete), b2 chaine@*(E+0x1C) commence "\SystemRoot\",
                                 b3 *(E+0xC)==E+0xC (tete de liste interne auto-referente),
                                 b4 Flink(E+0) dans loader, b5 Blink(E+4) dans loader, b6 E dans
                                 loader ; Data = E. Flags != masque = "trouve mais invalide". */
#define DJ_T_EXT_EDMP  0x42u  /* par candidat entree : dump [E, E+0x20) — 4 records
                                 (Arg = (idx<<8)|k, Data = qword). */
#define DJ_T_EXT_STA   0x43u  /* par candidat entree : BRUT, SANS interpretation (condition 4).
                                 Arg = *(UINT32*)(E+0x14) (statut BlImgLoadImage ; 0xC0000001 =
                                 initialisation par defaut, l'appel n'a JAMAIS eu lieu) ;
                                 Data = (*(UINT32*)(E+0x8) << 32) | *(UINT32*)(E+0)
                                 (base image, 0 par defaut | flink). */
#define DJ_T_EXT_NAME  0x44u  /* par occurrence de "halextvirt.dll" (UTF-16LE, casse ruche) :
                                 Arg = index ; Data = adresse. Hit " propre " = copie du nom de
                                 fichier de l'entree winload ([E+0x20]) ; autres hits = sous-chaines
                                 de la valeur complete copiee et des valeurs de ruche (indices). */

#define DJ_T_EXT_GMM  0x45u  /* v5C-fix2 : micro-marqueurs autour du GetMemoryMap d'ExtScan.
                                 PRE blx : Arg=0, Data=0 (preuve d'atteinte du call).
                                 POST blx : Arg=statut brut EFI ; Data=(MapSize<<32)|DescSize.
                                 Bornes violees (MapSize==0 / >16K / DescSize<40) :
                                 EXT_SCAN Arg=0xFFFFFFFD, Data=(DescSize<<32)|MapSize. */
#define DJ_BUILD_ID_V5  0x56354100u  /* 'v5A' : sondes PPI27/CP14/FB + MADT mono-GICC, SANS patch hal (arbitrage) */
#define DJ_BUILD_ID_V5B 0x56354200u  /* 'v5B' : v5A + GOP natif UNIQUE lineaire 1600x2560 + FB pleine zone EfiReservedMemoryType UC|WC + sonde FB LECTURE SEULE (bandes supprimees, arbitrage (b)) + ID_DFR0 */
#define DJ_BUILD_ID_V5C 0x56354300u  /* 'v5C' : v5B + sonde LOAD_STATUS (scan extensions HAL, lecture seule) + snapshot +4 KiB (Park.S) + STEP 12 sans attente 8 s (demande tao) */

/* FIMD1 / DSIM0 — lecture passive uniquement, jamais d'ecriture */
#define DJ_FIMD1_BASE       0x14400000u
#define DJ_FIMD_VIDCON0     0x00u
#define DJ_FIMD_VIDCON1     0x04u
#define DJ_FIMD_WINCON0     0x20u
#define DJ_FIMD_SHADOWCON   0x34u
#define DJ_FIMD_VIDW00ADD0B0 0xA0u
#define DJ_FIMD_TRIGCON     0x201A4u   /* offset donneur (chagalllteLib.c) */
/* ATTENTION : 0x145D0000 (DSIM0) N'EST PAS MAPPE dans la table MMU
   plateforme (seul FIMD1 0x14400000-0x144FFFFF existe). Toute lecture
   => Data Abort (prouve par le v4, PC 0x5BED9D28). NE PAS LIRE. */
#define DJ_DSIM0_BASE       0x145D0000u  /* INTERDIT DE LIRE (non mappe) */
#define DJ_DSIM_CONFIG      0x00u
#define DJ_DSIM_STATUS      0x18u

/**
 *  Appose un enregistrement. L'appelant DOIT etre a TPL >= TPL_CALLBACK
 *  (ou y monter) : l'append n'est pas reentrant face au heartbeat 1 Hz.
 *  Renvoie le seq attribue, 0 si journal plein/non init.
 **/
STATIC_INLINE
UINT32
DjWrite (
  IN UINT32  Type,
  IN UINT32  Arg,
  IN UINT64  Data
  )
{
  volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;
  volatile DJ_RECORD  *R;
  UINT32               N;

  if (H->HdrMagic != DJ_HDR_MAGIC) {
    return 0;
  }

  N = H->RecCount;
  if (N >= DJ_MAX_RECORDS) {
    return 0;
  }

  R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)N * DJ_REC_SIZE);
  R->RecMagic = DJ_REC_MAGIC;
  R->Seq      = N + 1u;
  R->BootSeq  = H->BootSeq;
  R->Hb       = H->HbCount;
  R->Type     = Type;
  R->Arg      = Arg;
  R->Data     = Data;
  /* mise a jour du compteur APRES le contenu, puis barriere memoire ARM
     (dmb sy) : la region est Strongly-Ordered mais la barriere garantit
     l'ordre meme vis-a-vis d'acces a de la memoire Normale. */
  H->RecCount = N + 1u;
  __asm__ volatile ("dsb 0xF" ::: "memory");
  return N + 1u;
}

/**
 *  Record CRITIQUE en DOUBLE : copie normale + compagnon bit-inverse
 *  (tous champs inverses, magic ~REC1). Detection des pertes 1->0 :
 *  A == ~B si sain ; reconstruction A | ~B. AUCUN gBS/TPL : utilisable
 *  partout, y compris post-ExitBootServices (notifies) et dans DiagSeq.
 **/
STATIC_INLINE
UINT32
DjWriteCrit (
  IN UINT32  Type,
  IN UINT32  Arg,
  IN UINT64  Data
  )
{
  volatile DJ_HEADER  *H = (volatile DJ_HEADER *)(UINTN)DJ_BASE;
  volatile DJ_RECORD  *R;
  UINT32               N;
  UINT32               S;

  S = DjWrite (Type, Arg, Data);
  if (S == 0) {
    return 0;
  }

  N = H->RecCount;
  if (N >= DJ_MAX_RECORDS) {
    return S;
  }

  R = (volatile DJ_RECORD *)(UINTN)(DJ_BASE + DJ_HDR_SIZE + (UINTN)N * DJ_REC_SIZE);
  R->RecMagic = DJ_INV_MAGIC;
  R->Seq      = ~S;
  R->BootSeq  = ~H->BootSeq;
  R->Hb       = ~H->HbCount;
  R->Type     = ~Type;
  R->Arg      = ~Arg;
  R->Data     = ~Data;
  H->RecCount = N + 1u;
  __asm__ volatile ("dsb 0xF" ::: "memory");
  return S;
}

/* ---- snapshot journal (GO v4g, precautions GPT-6.2) ----
   Copie brute du journal capturee au plus tot (entry DiagTraceDxe), AVANT
   toute modification ou initialisation du header ; exportee par DiagSeq
   vers la microSD apres ConnectAll. Bytes bruts : primaire ET inverse,
   aucune reconstruction. */
#define EFI_DIAG_JOURNAL_SNAPSHOT_PROTOCOL_GUID \
  { 0x7d9e4b1c, 0x6a2f, 0x4c8e, { 0x93, 0x5a, 0x0e, 0x00, 0x9e, 0x00, 0x00, 0x42 } }

#define DJ_SNAP_MAGIC  0x314A5053u   /* "SPJ1" */

typedef struct {
  UINT32  Magic;              /* DJ_SNAP_MAGIC */
  UINT32  Size;               /* DJ_RING_SIZE */
  UINT32  BootSeqAtCapture;   /* BootSeq brut post-reset (lecture apres copie) */
  UINT32  Reserved;
  VOID   *Data;               /* copie byte-exacte du journal pre-init */
} DJ_SNAPSHOT;

#endif /* __DIAG_JOURNAL_H__ */
