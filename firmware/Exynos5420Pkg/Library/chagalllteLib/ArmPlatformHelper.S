//
//  Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
//  SPDX-License-Identifier: BSD-2-Clause-Patent
//
//  ARM32 (ARMv7-A Cortex-A15) Platform Boot Helpers for Exynos 5420 (SM-T805Y)
//

#include <AsmMacroIoLib.h>
#include <Library/ArmLib.h>

//
// Exynos 5420 big.LITTLE topology:
//   Cluster 0 (Aff1 = 0): 4x Cortex-A15 (MPIDR 0x80000000 .. 0x80000003)
//   Cluster 1 (Aff1 = 1): 4x Cortex-A7  (MPIDR 0x80000100 .. 0x80000103)
// Primary boot core under S-Boot is Cluster 0, Core 0 (MPIDR Aff1=0, Aff0=0).
//

ASM_FUNC(ArmPlatformPeiBootAction)
  // S-Boot has already initialized DRAM, PLLs/clocks, FIMD1, UART2, GPIOs, and DWMMC.
  // Do NOT re-initialize DRAM or display clocks here.
  // Ensure CP10/CP11 (VFPv4 / NEON) full access in CPACR and enable FPEXC.EN
  // before entering PrePi C code (required for Windows RT / Windows 10 ARM32).
  mrc   p15, 0, r0, c1, c0, 2
  orr   r0, r0, #(0xF << 20)
  mcr   p15, 0, r0, c1, c0, 2
  isb
  mov   r0, #0x40000000
  vmsr  fpexc, r0
  isb
  bx    lr

// UINTN
// ArmPlatformGetPrimaryCoreMpId (
//   VOID
//   );
ASM_FUNC(ArmPlatformGetPrimaryCoreMpId)
  MOV32 (r0, FixedPcdGet32 (PcdArmPrimaryCore))
  bx    lr

// UINTN
// ArmPlatformIsPrimaryCore (
//   IN UINTN MpId
//   );
//
// CRITICAL (verified on Exynos 5420 silicon & live SM-T805Y dmesg):
//   Samsung S-Boot enters the payload on a single active boot CPU whose MPIDR
//   is often LITTLE cluster L0 (Aff1=1, Aff0=0), NOT 0x0000. Upstream PrePi
//   parks any core where ArmPlatformIsPrimaryCore() returns 0 via WFE, which
//   would permanently hang the only running CPU. Always return 1 on single-core
//   hand-off so PrePi always runs on the active S-Boot CPU.
ASM_FUNC(ArmPlatformIsPrimaryCore)
  mov   r0, #1
  bx    lr

// UINTN
// ArmPlatformGetCorePosition (
//   IN UINTN MpId
//   );
// Linear core index = (ClusterId * 4) + CoreId
ASM_FUNC(ArmPlatformGetCorePosition)
  and   r1, r0, #ARM_CORE_MASK
  and   r0, r0, #ARM_CLUSTER_MASK
  add   r0, r1, r0, LSR #6
  bx    lr
