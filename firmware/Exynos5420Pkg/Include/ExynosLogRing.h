/** @file
  Boot Log Ring Buffer for Exynos 5420 (SM-T805Y / chagalllte) USB & Screen Debug Logging.

  Every DEBUG() / SerialPortWrite() byte from PrePi onwards is written into a
  reserved 1 MiB ring buffer in Mid System RAM (0x40F00000 - 0x40FFFFFF),
  carved out of EFI_RESOURCE_SYSTEM_MEMORY in chagalllteMem.c. Once DXE starts
  UsbFnDxe + UsbLogDxe, the entire log from early boot onward streams live to
  a host PC over the standard micro-USB cable (VID:PID 1209:0001, bulk IN 0x81).

  The 16-byte header also stores a cross-module framebuffer cursor (FbCursor)
  and handoff flags (FbFlags) so PrePi, DxeCore, and all DXE drivers share one
  smooth on-screen early boot console on the 2560x1600 FIMD1 framebuffer until
  SimpleFbDxe GOP takes over for GraphicsConsoleDxe / UEFI Shell.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __EXYNOS_LOG_RING_H__
#define __EXYNOS_LOG_RING_H__

#include <Base.h>

#define LOG_RING_BASE        0x40F00000U
#define LOG_RING_SIZE        0x00100000U  // 1 MiB
#define LOG_RING_MAGIC       SIGNATURE_32 ('L', 'O', 'G', 'R')

#define LOG_RING_FB_INITED   BIT0
#define LOG_RING_FB_HANDOFF  BIT1

typedef struct {
  UINT32  Magic;
  UINT32  Head;
  UINT32  FbCursor;   // (Row << 16) | Col shared across PrePi & DXE modules
  UINT32  FbFlags;    // LOG_RING_FB_INITED | LOG_RING_FB_HANDOFF
  UINT8   Data[1];
} EXYNOS_LOG_RING;

#define LOG_RING_DATA_SIZE  (LOG_RING_SIZE - OFFSET_OF (EXYNOS_LOG_RING, Data))
#define LOG_RING            ((volatile EXYNOS_LOG_RING *)(UINTN)LOG_RING_BASE)

static inline
VOID
LogRingReset (
  VOID
  )
{
  LOG_RING->Head     = 0;
  LOG_RING->FbCursor = 0;
  LOG_RING->FbFlags  = 0;
  LOG_RING->Magic    = LOG_RING_MAGIC;
}

static inline
VOID
LogRingHandoffFramebuffer (
  VOID
  )
{
  if (LOG_RING->Magic == LOG_RING_MAGIC) {
    LOG_RING->FbFlags |= LOG_RING_FB_HANDOFF;
  }
}

static inline
VOID
LogRingAppend (
  IN CONST UINT8  *Buffer,
  IN UINTN        Length
  )
{
  volatile EXYNOS_LOG_RING  *Ring;
  UINT32                    Head;

  if ((Buffer == NULL) || (Length == 0)) {
    return;
  }

  Ring = LOG_RING;
  if (Ring->Magic != LOG_RING_MAGIC) {
    return;
  }

  Head = Ring->Head;
  while (Length-- > 0) {
    Ring->Data[Head % LOG_RING_DATA_SIZE] = *Buffer++;
    Head++;
  }

  Ring->Head = Head;
}

#endif // __EXYNOS_LOG_RING_H__
