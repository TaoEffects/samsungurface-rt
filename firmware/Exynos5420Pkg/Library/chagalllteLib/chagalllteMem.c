/** @file
  Virtual Memory Map and Hardware Carve-Out HOBs for Samsung Galaxy Tab S 10.5 LTE
  (SM-T805Y / chagalllte / Exynos 5420).

  Verified against live /proc/cmdline and /proc/iomem on SM-T805Y (T805YDOU1CVG1):
    - 0x20000000 - 0x25FFFFFF : Low System RAM (96 MB, WRITE_BACK)
    - 0x26000000 - 0x264FFFFF : Samsung Debug/TIMA carve-out (5 MB, UNCACHED_UNBUFFERED)
                                (sec_log@0x26000000, sec_tima_log@0x26202000, sec_avc_log@0x26404000)
    - 0x26500000 - 0x66FFFFFF : Mid System RAM (~1,035 MB, WRITE_BACK)
    - 0x67000000 - 0x67FFFFFF : Bootloader Framebuffer (16 MB aligned, WRITE_COMBINING)
                                (s3cfb.bootloaderfb=0x67000000, active 2560x1600x4 = 0xFA0000)
    - 0x68000000 - 0xDF9FFFFF : High System RAM (~1,914 MB, WRITE_BACK)
    - 0xDFA00000 - 0xE0000000 : TrustZone Secure RAM (STRICTLY UNMAPPED)

  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/ArmPlatformLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <ExynosLogRing.h>
#include <ExynosOsLog.h>

// Total descriptor slots (8 RAM/carve-out + 9 MMIO + 1 terminator = 18)
#define MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS  24

//
// ARM Parking Protocol v1 Code + Mailboxes (20 KiB = 5 x 4 KiB pages, directly above OS_LOG)
//   0x9E080000 : Park.S stub code (4 KiB)
//   0x9E081000 : CPU0..CPU3 mailboxes (16 KiB)
//
#define CHAGALLLTE_PARK_MAILBOX_BASE        0x9E080000U
#define CHAGALLLTE_PARK_MAILBOX_SIZE        0x00005000U

//
// Hardware RAM & Carve-Out Boundaries
//
#define CHAGALLLTE_LOW_RAM_BASE             0x20000000
#define CHAGALLLTE_LOW_RAM_SIZE             0x06000000  // 96 MB  (0x20000000 - 0x25FFFFFF)

#define CHAGALLLTE_SEC_DEBUG_BASE           0x26000000
#define CHAGALLLTE_SEC_DEBUG_SIZE           0x00500000  // 5 MB   (0x26000000 - 0x264FFFFF)

#define CHAGALLLTE_MID_RAM_BASE             0x26500000
#define CHAGALLLTE_MID_RAM_SIZE             0x40B00000  // 1035MB (0x26500000 - 0x66FFFFFF)

#define CHAGALLLTE_FB_BASE                  0x67000000
#define CHAGALLLTE_FB_SIZE                  0x01000000  // 16 MB  (0x67000000 - 0x67FFFFFF)

#define CHAGALLLTE_HIGH_RAM_BASE            0x68000000U
#define CHAGALLLTE_HIGH_RAM_SIZE            0x77A00000U // 1914MB (0x68000000 - 0xDF9FFFFF)

//
// Exynos 5420 MMIO Peripheral Regions
//
#define EXYNOS5420_SYSRAM_BASE              0x02020000
#define EXYNOS5420_SYSRAM_SIZE              0x00060000

#define EXYNOS5420_CMU_PMU_MCT_BASE         0x10000000
#define EXYNOS5420_CMU_PMU_MCT_SIZE         0x00480000

#define EXYNOS5420_GIC_BASE                 0x10480000
#define EXYNOS5420_GIC_SIZE                 0x00010000

#define EXYNOS5420_CCI_BASE                 0x10D20000
#define EXYNOS5420_CCI_SIZE                 0x00010000

#define EXYNOS5420_USB_DRD0_BASE            0x12000000
#define EXYNOS5420_USB_DRD0_SIZE            0x00200000  // DWC3 DRD0 (0x12000000) + USB3 PHY (0x12100000)

#define EXYNOS5420_PERIPH_MMC_UART_BASE     0x12200000
#define EXYNOS5420_PERIPH_MMC_UART_SIZE     0x00B00000  // Covers dw_mmc.0/1/2 (0x12200000-0x1222FFFF) & UART0-3 (0x12C00000-0x12C3FFFF)

#define EXYNOS5420_WAKEUP_GPIO_BASE         0x13400000
#define EXYNOS5420_WAKEUP_GPIO_SIZE         0x00020000  // GPIO_R (0x13400000: GPX0/GPX2) + GPIO_T (0x13410000: GPC0/GPC2/GPC3/GPY2)

#define EXYNOS5420_GPIO_A_BASE              0x14000000
#define EXYNOS5420_GPIO_A_SIZE              0x00010000  // GPIO_A (pinctrl_2 @ 0x14000000: GPE0/GPE1/GPF0/GPF1/GPG0/GPG1/GPG2/GPJ4)

#define EXYNOS5420_GPIO_B_BASE              0x14010000
#define EXYNOS5420_GPIO_B_SIZE              0x00010000  // GPIO_B (0x140100A0: GPB2 HSI2C3 SDA/SCL for S2MPS11 PMIC)

#define EXYNOS5420_FIMD1_BASE               0x14400000
#define EXYNOS5420_FIMD1_SIZE               0x00200000  // v6J : FIMD1 (0x14400000) + DSIM1 (0x14500000), device

/**
  Split [Base, Base + Size) out of the SYSTEM_MEMORY resource HOB list and
  publish it as EFI_RESOURCE_MEMORY_RESERVED instead (cleanly preventing
  overlapping resource HOBs for Samsung Debug/TIMA carve-outs).
**/
STATIC
VOID
CarveReservedRange (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN UINT64                Size
  )
{
  EFI_RESOURCE_ATTRIBUTE_TYPE  ResourceAttributes;
  EFI_PEI_HOB_POINTERS         NextHob;
  UINT64                       ResourceTop;
  EFI_PHYSICAL_ADDRESS         End;

  End = Base + Size;
  if ((Size == 0) || (End <= Base)) {
    return;
  }

  ResourceAttributes =
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    
    EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_THROUGH_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_TESTED;

  NextHob.Raw = GetHobList ();
  while ((NextHob.Raw = GetNextHob (EFI_HOB_TYPE_RESOURCE_DESCRIPTOR, NextHob.Raw)) != NULL) {
    if ((NextHob.ResourceDescriptor->ResourceType == EFI_RESOURCE_SYSTEM_MEMORY) &&
        (Base >= NextHob.ResourceDescriptor->PhysicalStart) &&
        (End <= (NextHob.ResourceDescriptor->PhysicalStart + NextHob.ResourceDescriptor->ResourceLength)))
    {
      ResourceTop = NextHob.ResourceDescriptor->PhysicalStart +
                    NextHob.ResourceDescriptor->ResourceLength;

      if (Base == NextHob.ResourceDescriptor->PhysicalStart) {
        NextHob.ResourceDescriptor->PhysicalStart  = End;
        NextHob.ResourceDescriptor->ResourceLength = ResourceTop - End;
      } else {
        NextHob.ResourceDescriptor->ResourceLength = Base - NextHob.ResourceDescriptor->PhysicalStart;
      }

      if (End < ResourceTop) {
        BuildResourceDescriptorHob (
          EFI_RESOURCE_SYSTEM_MEMORY,
          ResourceAttributes,
          End,
          ResourceTop - End
          );
      }

      BuildResourceDescriptorHob (
        EFI_RESOURCE_MEMORY_RESERVED,
        EFI_RESOURCE_ATTRIBUTE_PRESENT | EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE,
        Base,
        Size
        );
      return;
    }

    NextHob.Raw = GET_NEXT_HOB (NextHob);
  }
}

/**
  Return the Virtual Memory Map of the Exynos 5420 (SM-T805Y) platform and
  register resource/reservation HOBs so DXE never allocates inside bootloader
  carve-outs while still exposing all safe DRAM regions.
**/
VOID
ArmPlatformGetVirtualMemoryMap (
  IN ARM_MEMORY_REGION_DESCRIPTOR  **VirtualMemoryMap
  )
{
  ARM_MEMORY_REGION_DESCRIPTOR  *VirtualMemoryTable;
  UINTN                         Index;
  EFI_RESOURCE_ATTRIBUTE_TYPE   ResourceAttributes;

  ASSERT (VirtualMemoryMap != NULL);

  //
  // Split Samsung Debug/TIMA region (0x26000000 - 0x264FFFFF) cleanly out of
  // the initial 1 GB PcdSystemMemoryBase..PcdSystemMemorySize HOB and mark it
  // reserved so DXE allocators NEVER overwrite sec_log / sec_tima_log / sec_avc_log.
  //
  CarveReservedRange (CHAGALLLTE_SEC_DEBUG_BASE, CHAGALLLTE_SEC_DEBUG_SIZE);
  BuildMemoryAllocationHob (
    CHAGALLLTE_SEC_DEBUG_BASE,
    CHAGALLLTE_SEC_DEBUG_SIZE,
    EfiReservedMemoryType
    );

  //
  // Carve the first ~2 MiB (firmware bootstrap + its 36 KiB free tail) as
  // Reserved, so the OS-visible map has no sub-8-KiB-aligned Available
  // fragment at the very start of RAM.
  //
  BuildMemoryAllocationHob (
    0x20000000,
    0x00209000,
    EfiReservedMemoryType
    );

  //
  // Carve out the 1 MiB USB boot log ring (0x40F00000 - 0x40FFFFFF) so DXE
  // never allocates over early PrePi/DXE debug logs streamed by UsbLogDxe.
  //
  CarveReservedRange (LOG_RING_BASE, LOG_RING_SIZE);
  BuildMemoryAllocationHob (
    LOG_RING_BASE,
    LOG_RING_SIZE,
    EfiReservedMemoryType
    );

  //
  // Expose the remaining Mid System RAM between end of initial 1 GB DXE window
  // (0x60000000) and the framebuffer (0x67000000), plus High System RAM
  // (0x68000000 - 0xDF9FFFFF), stopping strictly below TrustZone (0xDFA00000).
  //
  ResourceAttributes =
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    
    EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_THROUGH_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_TESTED;

  BuildResourceDescriptorHob (
    EFI_RESOURCE_SYSTEM_MEMORY,
    ResourceAttributes,
    0x60000000,
    0x07000000  // 0x60000000 - 0x66FFFFFF (112 MB)
    );

  //
  // Declare the S-Boot active framebuffer (0x67000000 - 0x67FFFFFF) as MMIO
  // (NOT EfiReservedMemoryType) so Windows 10 15035 does not include it in
  // MmPhysicalMemoryBlock / PFN database or reclaim portions of it as RAM.
  //
  BuildResourceDescriptorHob (
    EFI_RESOURCE_MEMORY_MAPPED_IO,
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE,
    CHAGALLLTE_FB_BASE,
    CHAGALLLTE_FB_SIZE
    );

  //
  // Upper System RAM (0x68000000 - 0xDF9FFFFF), split around:
  //   - 0x9E000000 - 0x9E07FFFF : 512 KiB persistent OS log ring (survives warm reset)
  //   - 0x9E080000 - 0x9E083FFF :  16 KiB ARM Parking Protocol v1 mailbox (4 x 4 KiB pages)
  //
  BuildResourceDescriptorHob (
    EFI_RESOURCE_SYSTEM_MEMORY,
    ResourceAttributes,
    CHAGALLLTE_HIGH_RAM_BASE,
    OS_LOG_BASE - CHAGALLLTE_HIGH_RAM_BASE
    );

  //
  // Ring + parking mailbox reserved as ONE 1 MiB-aligned block (0x9E000000 -
  // 0x9E0FFFFF), so the kernel's 8 KiB memory-descriptor processing never sees a
  // sub-megabyte, unaligned Reserved hole.
  //
  BuildResourceDescriptorHob (
    EFI_RESOURCE_MEMORY_RESERVED,
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE,
    OS_LOG_BASE,
    0x00100000U
    );
  BuildMemoryAllocationHob (
    OS_LOG_BASE,
    0x00100000U,
    EfiReservedMemoryType
    );

  //
  // Upper System RAM (0x9E100000 - 0xDF9FFFFF), after the 1 MiB ring block.
  //
  BuildResourceDescriptorHob (
    EFI_RESOURCE_SYSTEM_MEMORY,
    ResourceAttributes,
    OS_LOG_BASE + 0x00100000U,
    (CHAGALLLTE_HIGH_RAM_BASE + CHAGALLLTE_HIGH_RAM_SIZE) - (OS_LOG_BASE + 0x00100000U)
    );

  VirtualMemoryTable = (ARM_MEMORY_REGION_DESCRIPTOR *)AllocatePages (
                         EFI_SIZE_TO_PAGES (
                           sizeof (ARM_MEMORY_REGION_DESCRIPTOR) *
                           MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS
                           )
                         );
  if (VirtualMemoryTable == NULL) {
    return;
  }

  Index = 0;

  //
  // 1. System RAM & Bootloader Carve-Outs (0x20000000 - 0xDF9FFFFF)
  //    TrustZone Secure RAM (0xDFA00000 - 0xE0000000) is intentionally omitted.
  //

  // Low System RAM (0x20000000 - 0x25FFFFFF, 96 MB)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_LOW_RAM_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_LOW_RAM_BASE;
  VirtualMemoryTable[Index].Length       = CHAGALLLTE_LOW_RAM_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Index++;

  // Samsung Debug / TIMA Carve-Out (0x26000000 - 0x264FFFFF, 5 MB)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_SEC_DEBUG_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_SEC_DEBUG_BASE;
  VirtualMemoryTable[Index].Length       = CHAGALLLTE_SEC_DEBUG_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
  Index++;

  // Mid System RAM (0x26500000 - 0x66FFFFFF, ~1035 MB)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_MID_RAM_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_MID_RAM_BASE;
  VirtualMemoryTable[Index].Length       = CHAGALLLTE_MID_RAM_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Index++;

  // S-Boot Bootloader Framebuffer (0x67000000 - 0x67FFFFFF, 16 MB aligned)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_FB_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_FB_BASE;
  VirtualMemoryTable[Index].Length       = CHAGALLLTE_FB_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED; // ARMv7 Normal Non-Cacheable / Write-Combining
  Index++;

  // High System RAM lower part (0x68000000 - 0x9DFFFFFF)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_HIGH_RAM_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_HIGH_RAM_BASE;
  VirtualMemoryTable[Index].Length       = OS_LOG_BASE - CHAGALLLTE_HIGH_RAM_BASE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Index++;

  // Persistent OS Log Ring (0x9E000000 - 0x9E07FFFF, 512 KiB uncached)
  VirtualMemoryTable[Index].PhysicalBase = OS_LOG_BASE;
  VirtualMemoryTable[Index].VirtualBase  = OS_LOG_BASE;
  VirtualMemoryTable[Index].Length       = OS_LOG_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
  Index++;

  // ARM Parking Protocol v1 Mailbox (0x9E080000 - 0x9E083FFF, 16 KiB uncached)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_PARK_MAILBOX_BASE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_PARK_MAILBOX_BASE;
  VirtualMemoryTable[Index].Length       = CHAGALLLTE_PARK_MAILBOX_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
  Index++;

  // High System RAM upper part (0x9E084000 - 0xDF9FFFFF)
  VirtualMemoryTable[Index].PhysicalBase = CHAGALLLTE_PARK_MAILBOX_BASE + CHAGALLLTE_PARK_MAILBOX_SIZE;
  VirtualMemoryTable[Index].VirtualBase  = CHAGALLLTE_PARK_MAILBOX_BASE + CHAGALLLTE_PARK_MAILBOX_SIZE;
  VirtualMemoryTable[Index].Length       = (CHAGALLLTE_HIGH_RAM_BASE + CHAGALLLTE_HIGH_RAM_SIZE) -
                                           (CHAGALLLTE_PARK_MAILBOX_BASE + CHAGALLLTE_PARK_MAILBOX_SIZE);
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Index++;

  //
  // 2. Exynos 5420 MMIO & Peripheral Regions (DEVICE)
  //

  // SYSRAM (Internal SRAM for SMP secondary core bring-up)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_SYSRAM_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_SYSRAM_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_SYSRAM_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // CMU / PMU / MCT (0x10000000 - 0x1047FFFF)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_CMU_PMU_MCT_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_CMU_PMU_MCT_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_CMU_PMU_MCT_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // GIC-400 Interrupt Controller (Dist 0x10481000, CPU 0x10482000)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_GIC_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_GIC_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_GIC_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // CCI-400 Cache Coherent Interconnect
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_CCI_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_CCI_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_CCI_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // USB 3.0 DRD0 (DWC3 @ 0x12000000) + DRD0 PHY (0x12100000) for USB Debug Logs
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_USB_DRD0_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_USB_DRD0_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_USB_DRD0_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // DWMMC (0x12200000, 0x12220000) + Samsung S5P UART2 (0x12C20000)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_PERIPH_MMC_UART_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_PERIPH_MMC_UART_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_PERIPH_MMC_UART_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // Wake-up GPIO (pinctrl_0: GPX0DAT 0x13400C04, GPX2DAT 0x13400C44) + GPIO_T (0x13410000)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_WAKEUP_GPIO_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_WAKEUP_GPIO_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_WAKEUP_GPIO_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // GPIO_A (pinctrl_2 @ 0x14000000: GPG1 TSP_RST for klimt touchscreen @ 0x140000A0)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_GPIO_A_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_GPIO_A_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_GPIO_A_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // GPIO_B (0x140100A0: GPB2 HSI2C3 SDA/SCL for S2MPS11 PMIC)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_GPIO_B_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_GPIO_B_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_GPIO_B_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // FIMD1 Display Controller (0x14400000 - 0x144FFFFF)
  VirtualMemoryTable[Index].PhysicalBase = EXYNOS5420_FIMD1_BASE;
  VirtualMemoryTable[Index].VirtualBase  = EXYNOS5420_FIMD1_BASE;
  VirtualMemoryTable[Index].Length       = EXYNOS5420_FIMD1_SIZE;
  VirtualMemoryTable[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  // End of Table
  VirtualMemoryTable[Index].PhysicalBase = 0;
  VirtualMemoryTable[Index].VirtualBase  = 0;
  VirtualMemoryTable[Index].Length       = 0;
  VirtualMemoryTable[Index].Attributes   = (ARM_MEMORY_REGION_ATTRIBUTES)0;

  ASSERT ((Index + 1) <= MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS);

  *VirtualMemoryMap = VirtualMemoryTable;
}
