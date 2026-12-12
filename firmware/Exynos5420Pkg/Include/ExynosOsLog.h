/** @file
  Persistent OS Log Ring Buffer (0x9E000000 - 0x9E07FFFF, 512 KiB) for
  post-ExitBootServices breadcrumbs (UEFI handoff + Windows halextmct).

  High DRAM survives warm resets on Exynos 5420 (SM-T805Y), so firmware
  never clears this ring on boot; entries can be dumped after reboot via
  usbdbg.py.

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __EXYNOS_OS_LOG_H__
#define __EXYNOS_OS_LOG_H__

#include <Base.h>

#define OS_LOG_BASE       0x9E000000U
#define OS_LOG_SIZE       0x00080000U  // 512 KiB
#define OS_LOG_MAGIC      SIGNATURE_32 ('O', 'S', 'L', 'G')

typedef struct {
  UINT32  Magic;
  UINT32  Head;
  UINT32  Reserved0;
  UINT32  Reserved1;
  UINT8   Data[1];
} EXYNOS_OS_LOG_RING;

#define OS_LOG_DATA_SIZE  (OS_LOG_SIZE - OFFSET_OF (EXYNOS_OS_LOG_RING, Data))
#define OS_LOG_RING       ((volatile EXYNOS_OS_LOG_RING *)(UINTN)OS_LOG_BASE)

static inline
VOID
OsLogAppendAscii (
  IN CONST CHAR8  *Str
  )
{
  volatile EXYNOS_OS_LOG_RING  *Ring;
  UINT32                       Head;

  if (Str == NULL) {
    return;
  }

  Ring = OS_LOG_RING;
  if (Ring->Magic != OS_LOG_MAGIC) {
    Ring->Head      = 0;
    Ring->Reserved0 = 0;
    Ring->Reserved1 = 0;
    Ring->Magic     = OS_LOG_MAGIC;
  }

  Head = Ring->Head;
  while (*Str != '\0') {
    Ring->Data[Head % OS_LOG_DATA_SIZE] = (UINT8)(*Str++);
    Head++;
  }

  Ring->Head = Head;
}

#endif // __EXYNOS_OS_LOG_H__
