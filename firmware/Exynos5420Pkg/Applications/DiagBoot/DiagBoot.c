/** @file
  DiagBoot.c — v4 : diagnostic SD autonome, integre au Firmware Volume.

  Contre-expertise GPT-6.2 (session 8) : le diagnostic ne doit dependre d'AUCUN
  systeme de fichiers externe. Cette version est integree au FV par le fdf et
  lancee depuis le menu ChagallUiApp (entree "FV Diagnostics") — la microSD
  n'est qu'un SUJET de diagnostic, jamais une dependance.

  Sorties (triple) :
    - Ecran : Print() via ConOut (le canvas UiApp est suspendu pendant StartImage)
    - Ring DEBUG 0x40F00000 : chaque ligne est aussi emise en DEBUG_INFO ->
      visible en direct dans la console de log du dashboard + persistee par
      SdLogDxe au ReadyToBoot
    - Fichier : DIAG-REPORT.TXT (UTF-16LE+BOM) ecrit best-effort sur TOUT
      volume FAT qui accepte l'ecriture

  Sections :
    0. Identite firmware + image chargee (LoadOptions, FilePath, LiDp)
    1. GPIO detection carte : GPX2CON/DAT/PUD (base 0x13400000, CD=bit4 actif bas)
       + interpretation. Skip si platforme non-Exynos (rig QEMU : FirmwareVendor).
    2. Controleur dw_mmc.2 (0x12220000) : dump ~20 registres dont CDETECT/STATUS/
       RINTSTS/CTRL. Lecture seule.
    3. Enumeration protocoles : BlockIo (avec lecture LBA0, signature MBR 55AA,
       secteur FAT32 BPB), DiskIo, SimpleFileSystem (OpenVolume + listing racine
       borne + recherche bootarm.efi/BCD/boot.sdi/boot.wim sur TOUS les volumes)
    4. Carte memoire UEFI complete + metriques contigues <2Go/<4Go (ramdisk RT81)
    5. GOP

  Discipline : lecture seule (hors DIAG-REPORT.TXT), toute attente bornee
  (<=30 s), aucun StartImage d'image tierce, aucun patch memoire.

  v3 -> v4 :
    - Plus aucune dependance au volume de lancement (DeviceHandle peut etre NULL
      quand on est charge depuis le FV).
    - Sections GPIO + registres MMC (demandees par GPT-6.2).
    - Recherche de fichiers cible sur TOUS les volumes SFS (pas seulement le notre).
    - Listing borne du repertoire racine de chaque volume.
    - Varargs 32 bits uniquement (heritage du fix v3 : jamais d'UINT64 direct
      en vararg sur ARM32 GCC).
*/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/GraphicsOutput.h>
#include <Guid/FileInfo.h>

#define LOG_MAX_CHARS   32768
#define SCRATCH_CHARS   512
#define KEY_WAIT_SECONDS 30

#define EXYNOS_GPIO_BASE   0x13400000u
#define GPX2CON   (EXYNOS_GPIO_BASE + 0x0C40u)
#define GPX2DAT   (EXYNOS_GPIO_BASE + 0x0C44u)
#define GPX2PUD   (EXYNOS_GPIO_BASE + 0x0C48u)
#define DWMMC2_BASE 0x12220000u

STATIC CHAR16 *mLog = NULL;
STATIC UINTN   mLogLen = 0;
STATIC BOOLEAN mIsExynos = FALSE;

/* ---------- sortie triple : ecran + ring DEBUG + tampon rapport ---------- */

STATIC
VOID
Log (
  IN CONST CHAR16 *Fmt,
  ...
  )
{
  VA_LIST     Args;
  CHAR16      Scratch[SCRATCH_CHARS];
  CHAR8       Ascii[SCRATCH_CHARS];
  UINTN       Len;
  UINTN       I;

  VA_START (Args, Fmt);
  UnicodeVSPrint (Scratch, sizeof (Scratch), Fmt, Args);
  VA_END (Args);

  Print (L"%s", Scratch);

  for (I = 0; I < SCRATCH_CHARS && Scratch[I] != L'\0'; I++) {
    Ascii[I] = (CHAR8)Scratch[I];
  }
  if (I < SCRATCH_CHARS) {
    Ascii[I] = '\0';
  }
  DEBUG ((DEBUG_INFO, "DiagBoot: %a\n", Ascii));

  if (mLog != NULL) {
    Len = StrLen (Scratch);
    if (mLogLen + Len < LOG_MAX_CHARS - 1) {
      CopyMem (&mLog[mLogLen], Scratch, Len * sizeof (CHAR16));
      mLogLen += Len;
    }
  }
}

STATIC
VOID
LogInit (
  VOID
  )
{
  mLog = AllocateZeroPool (LOG_MAX_CHARS * sizeof (CHAR16));
  mLogLen = 0;
}

/* ---------- sauvegarde best-effort sur TOUT volume FAT ecrivable ---------- */

STATIC
VOID
SaveReportAllVolumes (
  IN CONST CHAR16 *Phase
  )
{
  EFI_STATUS                       Status;
  UINTN                            HandleCount = 0;
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Idx;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  UINTN                            Size;
  UINT8                            Bom[2] = { 0xFF, 0xFE };
  UINTN                            Saved = 0;

  if (mLog == NULL) {
    return;
  }

  Status = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiSimpleFileSystemProtocolGuid,
                   NULL,
                   &HandleCount,
                   &Handles
                   );
  if (EFI_ERROR (Status) || (HandleCount == 0)) {
    Print (L"SaveReport(%s): aucun volume SFS (%r)\n", Phase, Status);
    return;
  }

  for (Idx = 0; Idx < HandleCount; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **) &Fs))) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }
    if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *) L"DIAG-REPORT.TXT",
                               EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
      Root->Close (Root);
      continue;
    }
    Size = 2;
    File->Write (File, &Size, Bom);
    Size = mLogLen * sizeof (CHAR16);
    if (!EFI_ERROR (File->Write (File, &Size, mLog)) && (Size == mLogLen * sizeof (CHAR16))) {
      Saved++;
    }
    File->Flush (File);
    File->Close (File);
    Root->Close (Root);
  }

  FreePool (Handles);
  Print (L"[rapport %s : DIAG-REPORT.TXT ecrit sur %d/%d volume(s)]\n", Phase,
         (UINT32) Saved, (UINT32) HandleCount);
}

/* ---------- attente touche bornee ---------- */

STATIC
EFI_STATUS
WaitKeyOrTimeout (
  IN UINTN Seconds
  )
{
  UINTN          I;
  EFI_INPUT_KEY  Key;

  for (I = 0; I < Seconds * 10; I++) {
    if (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) == EFI_SUCCESS) {
      return EFI_SUCCESS;
    }
    gBS->Stall (100000);  /* 0,1 s */
  }
  return EFI_TIMEOUT;
}

/* ---------- device paths ---------- */

STATIC
VOID
PrintDevicePathNodes (
  IN CHAR16                    *Prefix,
  IN EFI_DEVICE_PATH_PROTOCOL  *Dp
  )
{
  VOID    *DpCopy;
  CHAR16  *Text;
  UINT8   *B;
  UINTN    I;

  if (Dp == NULL) {
    Log (L"%s: <NULL>\n", Prefix);
    return;
  }
  DpCopy = DuplicateDevicePath (Dp);
  if (DpCopy == NULL) {
    Log (L"%s: <dup failed>\n", Prefix);
    return;
  }
  Text = ConvertDeviceNodeToText (DpCopy, TRUE, TRUE);
  Log (L"%s: %s\n", Prefix, (Text != NULL) ? Text : L"<no text>");
  if (Text != NULL) {
    FreePool (Text);
  }
  B = (UINT8 *) Dp;
  Log (L"%s hex:", Prefix);
  for (I = 0; I < 64 && B[I] != END_ENTIRE_DEVICE_PATH_SUBTYPE; I++) {
    Log (L"%02x", B[I]);
  }
  Log (L"\n");
  FreePool (DpCopy);
}

/* ---------- section 1+2 : GPIO + registres dw_mmc.2 ---------- */

STATIC
VOID
DumpSdHardware (
  VOID
  )
{
  UINT32  Con;
  UINT32  Dat;
  UINT32  Pud;
  UINT32  Cdetect;
  CONST struct { UINT32 Off; CONST CHAR8 *Name; } Regs[] = {
    { 0x000, "CTRL" }, { 0x004, "PWREN" }, { 0x008, "CLKDIV" }, { 0x00C, "CLKSRC" },
    { 0x010, "CLKENA" }, { 0x014, "TMOUT" }, { 0x018, "CTYPE" }, { 0x01C, "BLKSIZ" },
    { 0x020, "BYTCNT" }, { 0x024, "INTMASK" }, { 0x028, "CMDARG" }, { 0x02C, "CMD" },
    { 0x030, "RESP0" }, { 0x034, "RESP1" }, { 0x038, "RESP2" }, { 0x03C, "RESP3" },
    { 0x040, "MINTSTS" }, { 0x044, "RINTSTS" }, { 0x048, "STATUS" }, { 0x04C, "FIFOCNT" },
    { 0x050, "CDETECT" }, { 0x054, "WRTPRT" }, { 0x080, "card THRCTL?" }, { 0x088, "BMOD" }
  };
  UINTN  I;
  UINT32 Val;

  if (!mIsExynos) {
    Log (L"\n-- [1/2] GPIO + dw_mmc.2 : SKIPP (plateforme non-Exynos, rig) --\n");
    return;
  }

  Con     = MmioRead32 (GPX2CON);
  Dat     = MmioRead32 (GPX2DAT);
  Pud     = MmioRead32 (GPX2PUD);
  Cdetect = MmioRead32 (DWMMC2_BASE + 0x050);

  Log (L"\n-- [1] GPIO detection carte microSD (GPX2, actif bas) --\n");
  Log (L"  GPX2CON = 0x%08x (conflit pinmux si != 0x00000000 pour bit4)\n", Con);
  Log (L"  GPX2DAT = 0x%08x  ->  CD (bit4) = %d = %s\n", Dat,
       (INT32) ((Dat >> 4) & 1U),
       ((Dat & 0x10U) == 0U) ? L"CORTE PRESENTE" : L"CARTE ABSENTE");
  Log (L"  GPX2PUD = 0x%08x (bit4 pull-up attendu : PUD[9:8]=10)\n", Pud);
  Log (L"  dw_mmc.2 CDETECT = 0x%08x -> bit0=%d = %s\n", Cdetect,
       (INT32) (Cdetect & 1U),
       ((Cdetect & 1U) == 0U) ? L"CONTROLEUR : CORTE PRESENTE" : L"CONTROLEUR : ABSENTE");

  Log (L"\n-- [2] Controleur dw_mmc.2 @ 0x%08x (lecture seule) --\n", (UINT32) DWMMC2_BASE);
  for (I = 0; I < sizeof (Regs) / sizeof (Regs[0]); I++) {
    Val = MmioRead32 (DWMMC2_BASE + Regs[I].Off);
    Log (L"  +0x%03x [%a] = 0x%08x\n", (UINT32) Regs[I].Off, Regs[I].Name, Val);
  }
}

/* ---------- section 3 : enumeration protocoles + lecture LBA0 ---------- */

STATIC
VOID
DumpBlockIo (
  VOID
  )
{
  EFI_STATUS                 Status;
  UINTN                      Count = 0;
  EFI_HANDLE                 *Handles = NULL;
  UINTN                      Idx;
  EFI_BLOCK_IO_PROTOCOL      *BlkIo;
  EFI_DEVICE_PATH_PROTOCOL   *Dp;
  VOID                       *Buf;
  UINTN                      ReadSize;
  UINTN                      I;

  Log (L"\n-- [3a] BlockIo enumeration --\n");
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Log (L"  LocateHandleBuffer(BlockIo) -> %r count=%d\n", Status, (UINT32) Count);
    if (Handles != NULL) FreePool (Handles);
    return;
  }
  Log (L"  %d handle(s) BlockIo\n", (UINT32) Count);

  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo)) ||
        (BlkIo->Media == NULL)) {
      continue;
    }
    Log (L"  [%d] BlkIo: Logical=%d Removable=%d Present=%d BlockSize=%d LastBlock=0x%x IoAlign=%d RO=%d\n",
         (UINT32) Idx,
         (INT32) BlkIo->Media->LogicalPartition,
         (INT32) BlkIo->Media->RemovableMedia,
         (INT32) BlkIo->Media->MediaPresent,
         (UINT32) BlkIo->Media->BlockSize,
         (UINT32) BlkIo->Media->LastBlock,
         (UINT32) BlkIo->Media->IoAlign,
         (INT32) BlkIo->Media->ReadOnly);

    if (!gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **) &Dp)) {
      PrintDevicePathNodes (L"    devpath", Dp);
    } else {
      Log (L"    devpath: <none>\n");
    }

    if (BlkIo->Media->MediaPresent) {
      Buf = AllocateAlignedPages (1, (BlkIo->Media->IoAlign > 1U) ? BlkIo->Media->IoAlign : 1U);
      if (Buf == NULL) {
        continue;
      }
      ReadSize = (BlkIo->Media->BlockSize > 512U) ? BlkIo->Media->BlockSize : 512U;
      if (ReadSize > 4096U) {
        ReadSize = 4096U;
      }
      Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, ReadSize, Buf);
      Log (L"    ReadBlocks(LBA0,%d) -> %r\n", (UINT32) ReadSize, Status);
      if (!EFI_ERROR (Status)) {
        Log (L"    LBA0[0..15]:");
        for (I = 0; I < 16; I++) {
          Log (L" %02x", ((UINT8 *) Buf)[I]);
        }
        Log (L"\n");
        if ((((UINT8 *) Buf)[510] == 0x55) && (((UINT8 *) Buf)[511] == 0xAA)) {
          Log (L"    signature 0x55AA presente (MBR ou secteur boot FAT)\n");
          Log (L"    octets-per-sector=0x%02x%02x  type-part[0]=0x%02x\n",
               ((UINT8 *) Buf)[0x0C], ((UINT8 *) Buf)[0x0B], ((UINT8 *) Buf)[0x1C2]);
          if (CompareMem (&((UINT8 *) Buf)[0x52], "FAT32", 5) == 0) {
            Log (L"    => secteur boot FAT32 (FAT32@0x52)\n");
          } else {
            Log (L"    => probablement MBR (voir type 0x0C = FAT32 LBA)\n");
          }
        } else {
          Log (L"    pas de signature 0x55AA (carte absente / illisible ?)\n");
        }
      }
      FreeAlignedPages (Buf, 1);
    }
  }
  FreePool (Handles);
}

STATIC
VOID
DumpDiskIoCount (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Count = 0;
  EFI_HANDLE  *Handles = NULL;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiDiskIoProtocolGuid, NULL, &Count, &Handles);
  Log (L"\n-- [3b] DiskIo : %d handle(s) (%r) --\n",
       (UINT32) (EFI_ERROR (Status) ? 0 : Count), Status);
  if (Handles != NULL) {
    FreePool (Handles);
  }
}

/* fichiers cibles (GPT-6.2 : recherche bootarm.efi sur TOUS les volumes) */
STATIC CONST CHAR16 *mTargetFiles[] = {
  L"\\EFI\\Boot\\bootarm.efi",
  L"\\EFI\\Microsoft\\Boot\\bootarm.efi",
  L"\\EFI\\Microsoft\\Boot\\BCD",
  L"\\rt81-bootarm.efi",
  L"\\BootArmTest.efi",
  L"\\Boot\\boot.sdi",
  L"\\sources\\boot.wim",
  L"\\startup.nsh",
  L"\\DIAGBOOT.EFI",
  NULL
};

STATIC
VOID
DumpSfs (
  VOID
  )
{
  EFI_STATUS                       Status;
  UINTN                            Count = 0;
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Idx;
  UINTN                            T;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_DEVICE_PATH_PROTOCOL         *Dp;
  UINT8                            InfoBuf[1024];
  EFI_FILE_INFO                    *Info;
  UINTN                            Size;
  UINTN                            Entry;
  EFI_STATUS                       RdStatus;

  Log (L"\n-- [3c] SimpleFileSystem enumeration --\n");
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Log (L"  LocateHandleBuffer(SFS) -> %r count=%d\n", Status, (UINT32) Count);
    if (Handles != NULL) FreePool (Handles);
    return;
  }
  Log (L"  %d handle(s) SFS\n", (UINT32) Count);

  for (Idx = 0; Idx < Count; Idx++) {
    Log (L"\n  == Volume SFS [%d] ==\n", (UINT32) Idx);
    if (!gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **) &Dp)) {
      PrintDevicePathNodes (L"    voldev", Dp);
    }
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **) &Fs)) ||
        EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      Log (L"    OpenVolume -> ECHEC\n");
      continue;
    }

    /* listing borne du repertoire racine (24 entrees max) */
    Log (L"    -- racine --\n");
    for (Entry = 0; Entry < 24; Entry++) {
      Size = sizeof (InfoBuf);
      RdStatus = Root->Read (Root, &Size, InfoBuf);
      if (EFI_ERROR (RdStatus) || (Size == 0)) {
        if (RdStatus != EFI_END_OF_FILE) {
          Log (L"    Read(dir) -> %r (arret listing)\n", RdStatus);
        }
        break;
      }
      Info = (EFI_FILE_INFO *) InfoBuf;
      Log (L"     %s%s %d o\n",
           Info->FileName,
           (Info->Attribute & EFI_FILE_DIRECTORY) ? L"/" : L"",
           (UINT32) Info->FileSize);
    }

    /* fichiers cibles */
    for (T = 0; mTargetFiles[T] != NULL; T++) {
      Status = Root->Open (Root, &File, (CHAR16 *) mTargetFiles[T], EFI_FILE_MODE_READ, 0);
      if (!EFI_ERROR (Status)) {
        Size = sizeof (InfoBuf);
        Info = (EFI_FILE_INFO *) InfoBuf;
        if (!EFI_ERROR (File->GetInfo (File, &gEfiFileInfoGuid, &Size, Info))) {
          Log (L"    OK  %s (%d o)\n", mTargetFiles[T], (UINT32) Info->FileSize);
        } else {
          Log (L"    OK  %s (GetInfo %r)\n", mTargetFiles[T], Status);
        }
        File->Close (File);
      } else {
        Log (L"    --  %s -> %r\n", mTargetFiles[T], Status);
      }
    }
    Root->Close (Root);
  }
  FreePool (Handles);
}

/* ---------- section 4 : carte memoire UEFI + metriques ---------- */

STATIC
VOID
DumpMemoryMap (
  VOID
  )
{
  EFI_STATUS              Status;
  UINTN                   MemMapSize = 0;
  UINTN                   MapKey;
  UINTN                   DescSize;
  UINT32                  DescVersion;
  EFI_MEMORY_DESCRIPTOR   *Map;
  EFI_MEMORY_DESCRIPTOR   *D;
  UINTN                   Count;
  UINTN                   I;
  UINT64                  FreeTotal = 0;
  UINT64                  FreeBelow2G = 0;
  UINT64                  FreeBelow4G = 0;
  UINT64                  BestBelow2G = 0;
  UINT64                  BestBelow4G = 0;
  UINT64                  RunPages;
  UINT64                  RunStart;

  Status = gBS->GetMemoryMap (&MemMapSize, NULL, &MapKey, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    if (EFI_ERROR (Status)) {
      Log (L"GetMemoryMap(size) -> %r\n", Status);
      return;
    }
  }
  MemMapSize += 0x400;
  Map = AllocatePool (MemMapSize);
  if (Map == NULL) {
    Log (L"GetMemoryMap: alloc failed\n");
    return;
  }
  Status = gBS->GetMemoryMap (&MemMapSize, Map, &MapKey, &DescSize, &DescVersion);
  if (EFI_ERROR (Status)) {
    Log (L"GetMemoryMap -> %r\n", Status);
    FreePool (Map);
    return;
  }
  Count = MemMapSize / DescSize;
  Log (L"\n-- [4] Carte memoire UEFI : %d descripteurs (DescSize=%d) --\n",
       (UINT32) Count, (UINT32) DescSize);

  RunStart = 0;
  RunPages = 0;
  for (I = 0; I < Count; I++) {
    D = (EFI_MEMORY_DESCRIPTOR *) ((UINT8 *) Map + I * DescSize);
    Log (L"  [%2d] type=%2d start=0x%08x pages=0x%06x (%3d MB) attr=0x%x\n",
         (UINT32) I, (UINT32) D->Type, (UINTN) D->PhysicalStart,
         (UINTN) D->NumberOfPages,
         (UINT32) (D->NumberOfPages * 4096 / 1048576),
         (UINTN) D->Attribute);
    if (D->Type == EfiConventionalMemory) {
      FreeTotal += D->NumberOfPages;
      if (D->PhysicalStart < 0x80000000UL) {
        FreeBelow2G += D->NumberOfPages;
      }
      if (D->PhysicalStart < 0x100000000UL) {
        FreeBelow4G += D->NumberOfPages;
      }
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
  Log (L"  LIBRE total      : %d Mo\n", (UINT32) (FreeTotal * 4096 / 1048576));
  Log (L"  LIBRE sous 2 Go  : %d Mo\n", (UINT32) (FreeBelow2G * 4096 / 1048576));
  Log (L"  LIBRE sous 4 Go  : %d Mo\n", (UINT32) (FreeBelow4G * 4096 / 1048576));
  Log (L"  MAX contigu <2Go : %d Mo (0x%08x)\n",
       (UINT32) (BestBelow2G / 1048576), (UINT32) BestBelow2G);
  Log (L"  MAX contigu <4Go : %d Mo (0x%08x)\n",
       (UINT32) (BestBelow4G / 1048576), (UINT32) BestBelow4G);
  Log (L"  >> ramkit RT81 = 213 Mo contigus requis sous la limite winload\n");
  FreePool (Map);
}

/* ---------- section 5 : GOP ---------- */

STATIC
VOID
DumpGop (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **) &Gop);
  if (EFI_ERROR (Status)) {
    Log (L"\n[5] GOP: absent (%r)\n", Status);
    return;
  }
  Log (L"\n-- [5] GOP: mode=%d/%d  %dx%d  pixfmt=%d  base=0x%08x  size=0x%x --\n",
       (UINT32) Gop->Mode->Mode, (UINT32) Gop->Mode->MaxMode,
       (UINT32) Gop->Mode->Info->HorizontalResolution,
       (UINT32) Gop->Mode->Info->VerticalResolution,
       (UINT32) Gop->Mode->Info->PixelFormat,
       (UINT32) Gop->Mode->FrameBufferBase,
       (UINT32) Gop->Mode->FrameBufferSize);
}

/* ---------- main ---------- */

EFI_STATUS
EFIAPI
DiagBootMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  EFI_LOADED_IMAGE_PROTOCOL     *ThisImage;

  LogInit ();
  Log (L"\n=== DiagBoot v4 — diagnostic SD autonome (FV) ===\n");
  Log (L"Firmware: %s rev 0x%08x  UEFI 0x%x\n",
       gST->FirmwareVendor, (UINT32) gST->FirmwareRevision,
       (UINT32) ((gST->Hdr.Revision >> 16) & 0xFFFF));

  mIsExynos = (StrStr ((CHAR16 *) gST->FirmwareVendor, L"Chagall") != NULL) ||
              (StrStr ((CHAR16 *) gST->FirmwareVendor, L"chagall") != NULL) ||
              (StrStr ((CHAR16 *) gST->FirmwareVendor, L"Klimt") != NULL);
  Log (L"Plateforme Exynos detectee : %d (vendor='%s')\n", (INT32) mIsExynos,
       gST->FirmwareVendor);

  /* CPACR : etat VFP/NEON (CP10/CP11). Lecture CP15 sure dans tout etat.
     CP10/11 = 0b11 plein acces => les binaires Microsoft (VFP) passent ;
     0 => tout binaire utilisant VFP leve une exception opcode non defini. */
  {
    UINT32  Cpacr;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 2" : "=r" (Cpacr));
    Log (L"CPACR=0x%08x  CP10=%d CP11=%d => VFP %s\n",
         Cpacr,
         (INT32) ((Cpacr >> 20) & 0x3U),
         (INT32) ((Cpacr >> 22) & 0x3U),
         (((Cpacr >> 20) & 0x3U) == 0x3U) ? L"ACTIVE (plein acces)" : L"DESACTIVE");
  }

  /* [0] contexte de CETTE image */
  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **) &ThisImage);
  if (EFI_ERROR (Status)) {
    Log (L"[0] HandleProtocol(LoadedImage self) -> %r ; STOP\n", Status);
    return Status;
  }
  Log (L"[0] Self: DeviceHandle=%p ParentHandle=%p LoadOptionsSize=%d\n",
       ThisImage->DeviceHandle, ThisImage->ParentHandle,
       (UINT32) ThisImage->LoadOptionsSize);
  PrintDevicePathNodes (L"[0] Self FilePath", ThisImage->FilePath);
  {
    EFI_DEVICE_PATH_PROTOCOL *Dp = NULL;
    Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageDevicePathProtocolGuid, (VOID **) &Dp);
    Log (L"[0] Self LoadedImageDevicePath protocol: %r\n", Status);
    if (!EFI_ERROR (Status)) {
      PrintDevicePathNodes (L"[0] Self LiDp", Dp);
    }
  }

  /* [1]+[2] GPIO + registres controleur */
  DumpSdHardware ();

  /* [3] protocoles + lectures brutes + fichiers cibles */
  DumpBlockIo ();
  DumpDiskIoCount ();
  DumpSfs ();

  /* [4]+[5] memoire + GOP */
  DumpMemoryMap ();
  DumpGop ();

  Log (L"\n*** PHOTO MAINTENANT : sections ci-dessus ***\n");
  Log (L"\n=== DiagBoot v4 termine — ecriture du rapport... ===\n");
  SaveReportAllVolumes (L"final");
  WaitKeyOrTimeout (KEY_WAIT_SECONDS);
  return EFI_SUCCESS;
}
