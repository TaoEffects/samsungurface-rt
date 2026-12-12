/** @file
  Common ACPI 5.1 Table Definitions for Samsung Galaxy Tab S 10.5 LTE
  (SM-T805Y / chagalllte / Exynos 5420, ARM32).

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef EXYNOS5420_ACPI_TABLES_H_
#define EXYNOS5420_ACPI_TABLES_H_

#include <IndustryStandard/Acpi60.h>
#include <Library/AcpiLib.h>

#define EXYNOS5420_ACPI_OEM_ID            'S', 'A', 'M', 'S', 'N', 'G'
#define EXYNOS5420_ACPI_OEM_TABLE_ID      SIGNATURE_64 ('C', 'H', 'A', 'G', 'A', 'L', 'L', ' ')
#define EXYNOS5420_ACPI_OEM_REVISION      0x20261202
#define EXYNOS5420_ACPI_CREATOR_ID        SIGNATURE_32 ('E', 'X', 'Y', 'N')
#define EXYNOS5420_ACPI_CREATOR_REVISION  0x00000001

#define EXYNOS5420_ACPI_HEADER(Signature, Type, Revision) { \
    Signature,                                              \
    sizeof (Type),                                          \
    Revision,                                               \
    0,                                                      \
    { EXYNOS5420_ACPI_OEM_ID },                             \
    EXYNOS5420_ACPI_OEM_TABLE_ID,                           \
    EXYNOS5420_ACPI_OEM_REVISION,                           \
    EXYNOS5420_ACPI_CREATOR_ID,                             \
    EXYNOS5420_ACPI_CREATOR_REVISION                        \
  }

//
// Exynos 5420 GIC-400 Virtualization Interface Addresses
//
#define EXYNOS5420_GICH_BASE              0x10484000
#define EXYNOS5420_GICV_BASE              0x10486000
#define EXYNOS5420_GIC_VGIC_MAINT_GSIV    25

//
// ARM Generic Architected Timer PPIs (GIC INTIDs = 16 + PPI#)
//
#define EXYNOS5420_TIMER_SEC_PL1_GSIV     29
#define EXYNOS5420_TIMER_NONSEC_PL1_GSIV  30
#define EXYNOS5420_TIMER_VIRT_GSIV        27
#define EXYNOS5420_TIMER_NONSEC_PL2_GSIV  26

//
// ARM Parking Protocol v1 Code + Mailboxes (20 KiB = 1 code page @ 0x9E080000
// + 4 x 4 KiB mailbox pages @ 0x9E081000..0x9E084FFF, reserved uncached
// directly above the 512 KiB persistent OS log ring at 0x9E000000).
//
#define EXYNOS5420_PARK_CODE_BASE         0x9E080000ULL
#define EXYNOS5420_PARK_MAILBOX_BASE      0x9E081000ULL
#define EXYNOS5420_PARK_REGION_SIZE       0x00005000U

#endif // EXYNOS5420_ACPI_TABLES_H_
