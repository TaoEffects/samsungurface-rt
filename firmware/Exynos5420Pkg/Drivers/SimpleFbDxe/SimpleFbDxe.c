/** @file
  Standalone Graphics Output Protocol (GOP) Driver for Samsung Galaxy Tab S 8.4 Wi-Fi
  (SM-T700 / klimtwifi / Exynos 5420).

  Reuses S-Boot's pre-initialized FIMD1 / MIPI-DSI1 framebuffer:
    BaseAddress : 0x67000000 (s3cfb.bootloaderfb=0x67000000)
    Resolution  : 1600 x 2560 (portrait), 32 bpp, Stride = 1600 pixels (6400 bytes)
    Active Size : 0x00FA0000 bytes (16,384,000 bytes)

  Troubleshooting Color Inversion:
    If blue UI highlights render as orange/red on the Super AMOLED panel, set
    SIMPLEFB_SWAP_RB to 1 below to switch PixelBlueGreenRedReserved8BitPerColor
    to PixelRedGreenBlueReserved8BitPerColor and swap R/B channels in Blt().

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/GraphicsOutput.h>
#include <ExynosLogRing.h>

// Set to 1 if red and blue channels appear swapped on the AMOLED panel.
#define SIMPLEFB_SWAP_RB  0

// FIMD1 hardware TE trigger (SM-T700 S6E3HA1 AMOLED, CONFIG_FB_HW_TRIGGER=y)
#define EXYNOS5420_FIMD1_BASE           0x14400000U
#define FIMD1_VIDCON0_OFFSET            0x0000U
#define FIMD1_TRIGCON_OFFSET            0x201A4U
#define FIMD1_TRIGCON_HWTRIGEN_PER_RGB  BIT31
#define FIMD1_TRIGCON_HWTRGMASK         BIT4
#define FIMD1_TRIGCON_HWTRGEN           BIT3
#define FIMD1_TRIGCON_SW_MASK           (BIT1 | BIT0)

STATIC
VOID
SimpleFbTriggerRefresh (
  VOID
  )
{
  UINT32  Trig;

  Trig  = MmioRead32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET);
  Trig &= ~FIMD1_TRIGCON_SW_MASK;
  Trig |= FIMD1_TRIGCON_HWTRIGEN_PER_RGB | FIMD1_TRIGCON_HWTRGMASK | FIMD1_TRIGCON_HWTRGEN;
  MmioWrite32 (EXYNOS5420_FIMD1_BASE + FIMD1_TRIGCON_OFFSET, Trig);
}

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          DisplayDeviceNode;
  EFI_DEVICE_PATH_PROTOCOL    End;
} SIMPLEFB_DEVICE_PATH;
#pragma pack()

STATIC SIMPLEFB_DEVICE_PATH  mSimpleFbDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    // Unique vendor GUID for Exynos 5420 SimpleFb GOP
    { 0x5420fb01, 0x805a, 0x4c68, { 0x9b, 0x10, 0x67, 0x00, 0x00, 0x00, 0x25, 0x60 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      (UINT8)(sizeof (EFI_DEVICE_PATH_PROTOCOL)),
      (UINT8)((sizeof (EFI_DEVICE_PATH_PROTOCOL)) >> 8)
    }
  }
};

/* v5B (arbitrage Claude+ChatGPT 15/12) : MODE UNIQUE natif lineaire 1600x2560 BGRX.
   Le mode 0 PixelBltOnly est SUPPRIME : winload ne bascule jamais en mode lineaire
   (constate run v5A-fix3 : FB_MODE a l'EBS = 800x1280 PixelBltOnly, FrameBufferBase=0)
   -> Windows n'avait AUCUN framebuffer exploitable (logo invisible, bugcheck invisible,
   FINDING B ChatGPT : PixelBltOnly non supporte par Microsoft). Console UEFI petite
   acceptee pour ce test. */
#define SIMPLEFB_MODE_NATIVE     0
#define SIMPLEFB_MODE_COUNT      1

STATIC EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  mSimpleFbModes[SIMPLEFB_MODE_COUNT];
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE     mSimpleFbMode;
STATIC UINT32                                *mHwFbBase;
STATIC UINTN                                 mHwFbSize;
STATIC UINTN                                 mHwStride;

static inline
UINT32
BltPixelToFbPixel (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Pixel
  )
{
#if SIMPLEFB_SWAP_RB
  return ((UINT32)Pixel.Red) |
         (((UINT32)Pixel.Green) << 8) |
         (((UINT32)Pixel.Blue) << 16) |
         (0xFFU << 24);
#else
  return ((UINT32)Pixel.Blue) |
         (((UINT32)Pixel.Green) << 8) |
         (((UINT32)Pixel.Red) << 16) |
         (0xFFU << 24);
#endif
}

static inline
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
FbPixelToBltPixel (
  IN UINT32  RawPixel
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Pixel;

#if SIMPLEFB_SWAP_RB
  Pixel.Red      = (UINT8)(RawPixel & 0xFF);
  Pixel.Green    = (UINT8)((RawPixel >> 8) & 0xFF);
  Pixel.Blue     = (UINT8)((RawPixel >> 16) & 0xFF);
  Pixel.Reserved = 0;
#else
  Pixel.Blue     = (UINT8)(RawPixel & 0xFF);
  Pixel.Green    = (UINT8)((RawPixel >> 8) & 0xFF);
  Pixel.Red      = (UINT8)((RawPixel >> 16) & 0xFF);
  Pixel.Reserved = 0;
#endif
  return Pixel;
}

/**
  Returns information for an available graphics mode.
**/
EFI_STATUS
EFIAPI
SimpleFbQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info
  )
{
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *ModeInfo;

  if ((This == NULL) || (SizeOfInfo == NULL) || (Info == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (ModeNumber >= This->Mode->MaxMode) {
    return EFI_INVALID_PARAMETER;
  }

  ModeInfo = AllocateCopyPool (
               sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
               &mSimpleFbModes[ModeNumber]
               );
  if (ModeInfo == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *SizeOfInfo = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  *Info       = ModeInfo;
  return EFI_SUCCESS;
}

STATIC BOOLEAN  mFbHandedOff = FALSE;

STATIC
VOID
SimpleFbEnsureHandoff (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *This
  )
{
  if (!mFbHandedOff) {
    mFbHandedOff = TRUE;
    LogRingHandoffFramebuffer ();
    SetMem32 (
      (VOID *)mHwFbBase,
      mHwFbSize,
      0xFF000000
      );
    WriteBackDataCacheRange (
      (VOID *)mHwFbBase,
      mHwFbSize
      );
    SimpleFbTriggerRefresh ();
  }
}

/**
  Set the video device into the specified mode and clear the framebuffer.
**/
EFI_STATUS
EFIAPI
SimpleFbSetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *This,
  IN UINT32                        ModeNumber
  )
{
  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (ModeNumber >= This->Mode->MaxMode) {
    return EFI_UNSUPPORTED;
  }

  This->Mode->Mode = ModeNumber;
  This->Mode->Info = &mSimpleFbModes[ModeNumber];
  This->Mode->FrameBufferBase = (EFI_PHYSICAL_ADDRESS)(UINTN)mHwFbBase;
  This->Mode->FrameBufferSize = mHwFbSize;

  // Hand off the framebuffer from the early boot-log console to UEFI GOP cleanly
  mFbHandedOff = TRUE;
  LogRingHandoffFramebuffer ();

  // Clear hardware framebuffer to black on mode set and clean cache so FIMD1 DMA sees it
  SetMem32 (
    (VOID *)mHwFbBase,
    mHwFbSize,
    0xFF000000
    );
  WriteBackDataCacheRange (
    (VOID *)mHwFbBase,
    mHwFbSize
    );
  SimpleFbTriggerRefresh ();

  return EFI_SUCCESS;
}

/**
  Blt a rectangle of pixels on the graphics screen.
**/
EFI_STATUS
EFIAPI
SimpleFbBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuffer OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta OPTIONAL
  )
{
  UINT32      *FbBase;
  UINTN       ScreenWidth;
  UINTN       ScreenHeight;
  UINTN       PixelsPerScanLine;
  UINTN       BltRowPixels;
  UINTN       Row;
  UINTN       Col;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;
  BOOLEAN     DirtyFb;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  SimpleFbEnsureHandoff (This);

  if ((UINT32)BltOperation >= EfiGraphicsOutputBltOperationMax) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Width == 0) || (Height == 0)) {
    return EFI_SUCCESS;
  }

  FbBase            = mHwFbBase;
  ScreenWidth       = This->Mode->Info->HorizontalResolution;
  ScreenHeight      = This->Mode->Info->VerticalResolution;
  PixelsPerScanLine = mHwStride;
  Status            = EFI_SUCCESS;
  DirtyFb           = FALSE;

  if (Delta == 0) {
    BltRowPixels = Width;
  } else {
    BltRowPixels = Delta / sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  }

  // Raise to TPL_NOTIFY so periodic timer callbacks cannot interleave framebuffer writes
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);

  switch (BltOperation) {
    case EfiBltVideoFill:
      if ((BltBuffer == NULL) ||
          (DestinationX + Width > ScreenWidth) ||
          (DestinationY + Height > ScreenHeight))
      {
        Status = EFI_INVALID_PARAMETER;
        break;
      }

      {
        UINT32  FillColor = BltPixelToFbPixel (*BltBuffer);
        for (Row = 0; Row < Height; Row++) {
          UINT32  *Dst = FbBase + ((DestinationY + Row) * PixelsPerScanLine) + DestinationX;
          SetMem32 (Dst, Width * sizeof (UINT32), FillColor);
        }
      }
      DirtyFb = TRUE;
      break;

    case EfiBltVideoToBltBuffer:
      if ((BltBuffer == NULL) ||
          (SourceX + Width > ScreenWidth) ||
          (SourceY + Height > ScreenHeight))
      {
        Status = EFI_INVALID_PARAMETER;
        break;
      }

      for (Row = 0; Row < Height; Row++) {
        UINT32                         *Src = FbBase + ((SourceY + Row) * PixelsPerScanLine) + SourceX;
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dst = BltBuffer + ((DestinationY + Row) * BltRowPixels) + DestinationX;
        for (Col = 0; Col < Width; Col++) {
          Dst[Col] = FbPixelToBltPixel (Src[Col]);
        }
      }
      break;

    case EfiBltBufferToVideo:
      if ((BltBuffer == NULL) ||
          (DestinationX + Width > ScreenWidth) ||
          (DestinationY + Height > ScreenHeight))
      {
        Status = EFI_INVALID_PARAMETER;
        break;
      }

      for (Row = 0; Row < Height; Row++) {
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Src = BltBuffer + ((SourceY + Row) * BltRowPixels) + SourceX;
        UINT32                         *Dst = FbBase + ((DestinationY + Row) * PixelsPerScanLine) + DestinationX;
#if SIMPLEFB_SWAP_RB
        for (Col = 0; Col < Width; Col++) {
          Dst[Col] = BltPixelToFbPixel (Src[Col]);
        }
#else
        CopyMem (Dst, Src, Width * sizeof (UINT32));
#endif
      }
      DirtyFb = TRUE;
      break;

    case EfiBltVideoToVideo:
      if ((SourceX + Width > ScreenWidth) || (SourceY + Height > ScreenHeight) ||
          (DestinationX + Width > ScreenWidth) || (DestinationY + Height > ScreenHeight))
      {
        Status = EFI_INVALID_PARAMETER;
        break;
      }

      {
        UINTN  CopyH = Height;
        UINTN  CopyW = Width;
        UINTN  SrcY0 = SourceY;
        UINTN  DstY0 = DestinationY;
        UINTN  SrcX0 = SourceX;
        UINTN  DstX0 = DestinationX;

        if (DstY0 > SrcY0) {
          // Copy bottom-to-top to handle overlapping regions safely
          for (Row = CopyH; Row > 0; Row--) {
            UINT32  *Src = FbBase + ((SrcY0 + Row - 1) * PixelsPerScanLine) + SrcX0;
            UINT32  *Dst = FbBase + ((DstY0 + Row - 1) * PixelsPerScanLine) + DstX0;
            CopyMem (Dst, Src, CopyW * sizeof (UINT32));
          }
        } else {
          for (Row = 0; Row < CopyH; Row++) {
            UINT32  *Src = FbBase + ((SrcY0 + Row) * PixelsPerScanLine) + SrcX0;
            UINT32  *Dst = FbBase + ((DstY0 + Row) * PixelsPerScanLine) + DstX0;
            CopyMem (Dst, Src, CopyW * sizeof (UINT32));
          }
        }
      }
      DirtyFb = TRUE;
      break;

    default:
      Status = EFI_INVALID_PARAMETER;
      break;
  }

  if (DirtyFb) {
    // Clean only the modified scanlines so FIMD1 DMA reads coherent pixels
    WriteBackDataCacheRange (
      FbBase + (DestinationY * PixelsPerScanLine),
      Height * PixelsPerScanLine * sizeof (UINT32)
      );
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  mSimpleFbGop = {
  SimpleFbQueryMode,
  SimpleFbSetMode,
  SimpleFbBlt,
  &mSimpleFbMode
};

/**
  Driver Entry Point: Install DevicePath and GOP over the S-Boot framebuffer.
**/
EFI_STATUS
EFIAPI
PanelBrightnessProbeAndApply (
  VOID
  );

EFI_STATUS
EFIAPI
SimpleFbDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;
  UINT32      Width;
  UINT32      Height;
  UINT32      Stride;
  UINT32      Bpp;
  UINT32      FbBase;
  UINTN       FbSize;

  FbBase = FixedPcdGet32 (PcdFbBaseAddress);
  Width  = FixedPcdGet32 (PcdFbWidth);
  Height = FixedPcdGet32 (PcdFbHeight);
  Stride = FixedPcdGet32 (PcdFbStride);
  Bpp    = FixedPcdGet32 (PcdFbBpp);
  FbSize = (UINTN)Stride * (UINTN)Height * ((UINTN)Bpp / 8);

  mHwFbBase = (UINT32 *)(UINTN)FbBase;
  mHwFbSize = FbSize;
  mHwStride = Stride;

  /* v5B : reservation de la PLEINE zone 0x67000000-0x67FFFFFF (16 MiB) en
     EfiReservedMemoryType, puis attributs GCD UC|WC (arbitrage (a) Claude+
     ChatGPT : la zone doit sortir de la carte memoire que Windows peut
     allouer, sans chevauchement ressource RAM, sans alias WB incompatible).
     Statuts journalises ; si AllocatePages echoue (pages deja alloues), on
     continue : la relecture verifie la carte, pas le log. */
  {
    EFI_PHYSICAL_ADDRESS  ResBase = (EFI_PHYSICAL_ADDRESS)(UINTN)FbBase;
    UINTN                 ResPages = SIZE_16MB / SIZE_4KB;
    EFI_STATUS            ResStatus;

    /* pousser les lignes D-cache sales de l'affichage early-boot AVANT le
       changement d'attributs (sinon alias WB->UC avec lignes non ecrites) */
    WriteBackDataCacheRange ((VOID *)(UINTN)FbBase, FbSize);

    ResStatus = gBS->AllocatePages (
                       AllocateAddress,
                       EfiReservedMemoryType,
                       ResPages,
                       &ResBase
                       );
    DEBUG ((DEBUG_INFO, "SimpleFbDxe v5B: AllocatePages reserved %u pages @ 0x%lx = %r\n",
            (UINT32)ResPages, ResBase, ResStatus));
    if (!EFI_ERROR (ResStatus)) {
      EFI_STATUS  AttrStatus;

      AttrStatus = gDS->SetMemorySpaceAttributes (
                          ResBase,
                          SIZE_16MB,
                          EFI_MEMORY_UC | EFI_MEMORY_WC
                          );
      DEBUG ((DEBUG_INFO, "SimpleFbDxe v5B: SetMemorySpaceAttributes(UC|WC) = %r\n", AttrStatus));
    }
  }

  ZeroMem (mSimpleFbModes, sizeof (mSimpleFbModes));

  // v5B : MODE UNIQUE natif lineaire (1600x2560 BGRX, stride 1600), actif des l'installation
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].Version              = 0;
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].HorizontalResolution = Width;
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].VerticalResolution   = Height;
#if SIMPLEFB_SWAP_RB
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].PixelFormat          = PixelRedGreenBlueReserved8BitPerColor;
#else
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].PixelFormat          = PixelBlueGreenRedReserved8BitPerColor;
#endif
  mSimpleFbModes[SIMPLEFB_MODE_NATIVE].PixelsPerScanLine    = Stride;

  mSimpleFbMode.MaxMode         = SIMPLEFB_MODE_COUNT;
  mSimpleFbMode.Mode            = SIMPLEFB_MODE_NATIVE;
  mSimpleFbMode.Info            = &mSimpleFbModes[SIMPLEFB_MODE_NATIVE];
  mSimpleFbMode.SizeOfInfo      = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  mSimpleFbMode.FrameBufferBase = (EFI_PHYSICAL_ADDRESS)(UINTN)mHwFbBase;
  mSimpleFbMode.FrameBufferSize = mHwFbSize;

  // Leave early PrePi/DXE framebuffer boot log visible until GraphicsConsoleDxe calls SetMode/Blt.
  WriteBackDataCacheRange ((VOID *)(UINTN)FbBase, FbSize);
  SimpleFbTriggerRefresh ();

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mSimpleFbDevicePath,
                  &gEfiGraphicsOutputProtocolGuid,
                  &mSimpleFbGop,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SimpleFbDxe: Failed to install GOP: %r\n", Status));
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "SimpleFbDxe: Installed %ux%u@%ubpp GOP at 0x%08x (size 0x%x)\n",
    Width,
    Height,
    Bpp,
    FbBase,
    (UINT32)FbSize
    ));

  /* v6L : etat reel de l affichage laisse par S-Boot (adresse balayee par FIMD1,
     fenetre, mode) + mode de demarrage PMU, pour le diagnostic de l ecran noir. */
  DEBUG ((DEBUG_INFO,
    "BOOTDIAG: VIDCON0=0x%08x WINCON0=0x%08x SHADOW=0x%08x W0ADD0B0=0x%08x W0ADD0B1=0x%08x W0ADD1B0=0x%08x\n",
    MmioRead32 (0x14400000U), MmioRead32 (0x14400020U), MmioRead32 (0x14400034U),
    MmioRead32 (0x144000A0U), MmioRead32 (0x144000A4U), MmioRead32 (0x144000D0U)));
  DEBUG ((DEBUG_INFO,
    "BOOTDIAG: PMU RST_STAT=0x%08x INFORM2=0x%08x INFORM3=0x%08x INFORM0=0x%08x INFORM1=0x%08x\n",
    MmioRead32 (0x10040404U), MmioRead32 (0x10040808U), MmioRead32 (0x1004080CU),
    MmioRead32 (0x10040800U), MmioRead32 (0x10040804U)));

  /* v6J (G3 Gemini, Phase A lecture seule) : etat DSIM1 + registres S6E3HA1
     relus vers le LOG_RING. Aucun reglage de luminosite (Phase B a 0). */
  PanelBrightnessProbeAndApply ();

  return EFI_SUCCESS;
}
