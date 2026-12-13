//
// Secondary-core entry and ARM ACPI Parking Protocol v1 loop for Exynos 5420
// (Samsung Galaxy Tab S 10.5 LTE / SM-T805Y, ARM32 Cortex-A15 cluster).
//
// Samsung TrustZone releases a freshly powered secondary A15 core to the
// physical address written at SYSRAM_NS + 0x1C (0x0207301C) in Non-Secure SVC
// mode, ARM state, MMU and caches disabled.
//
// Each core owns a 4 KiB mailbox at MailboxBase + (MPIDR.Aff0 << 12):
//   0x000  ProcessorId   (0xFFFFFFFF while parked; OS writes target GIC ID)
//   0x008  JumpAddress   (64-bit physical entry point written by OS)
//   0x800  FW_STATE      (1 = parked, 2 = released to OS)
//   0x804  FW_GIC_ID     (core's own GIC CPU interface number)
//   0x808  FW_ACTLR
//   0x80C  FW_CPSR
//   0x810  FW_MPIDR
//   0x814  FW_SCTLR
//
// Copyright (c) 2026, Exynos5420Pkg Contributors. All rights reserved.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#define MB_PROCESSOR_ID  0x000
#define MB_JUMP_ADDRESS  0x008
#define FW_STATE         0x800
#define FW_GIC_ID        0x804
#define FW_ACTLR         0x808
#define FW_CPSR          0x80C
#define FW_MPIDR         0x810
#define FW_SCTLR         0x814
#define FW_JUMP_SEEN     0x818

#define GICC_CTLR        0x000
#define GICC_PMR         0x004
#define GICC_IAR         0x00C
#define GICC_EOIR        0x010
#define GICD_ISENABLER0  0x100
#define GICD_IPRIORITYR0 0x400
#define GICD_ITARGETSR0  0x800

  .text
  .arm
  .align 5

  .global MpParkStart
  .global MpParkLiterals
  .global MpParkEnd

MpParkStart:
  cpsid   aif

  // Enable CP10/CP11 full access in CPACR for VFPv4/NEON readiness
  mrc     p15, 0, r0, c1, c0, 2
  orr     r0, r0, #0x00F00000
  mcr     p15, 0, r0, c1, c0, 2
  isb

  mrc     p15, 0, r4, c0, c0, 5         // MPIDR
  and     r5, r4, #3                    // core index within cluster
  adr     r6, MpParkLiterals
  ldr     r7, [r6, #0]                  // mailbox base
  ldr     r8, [r6, #4]                  // GICC base
  ldr     r9, [r6, #8]                  // GICD base
  add     r7, r7, r5, lsl #12           // this core's 4 KiB mailbox

  str     r4, [r7, #FW_MPIDR]
  mrs     r0, cpsr
  str     r0, [r7, #FW_CPSR]
  mrc     p15, 0, r0, c1, c0, 1
  str     r0, [r7, #FW_ACTLR]
  mrc     p15, 0, r0, c1, c0, 0
  str     r0, [r7, #FW_SCTLR]

  // Determine own GIC CPU interface ID from banked GICD_ITARGETSR0
  ldr     r0, [r9, #GICD_ITARGETSR0]
  and     r0, r0, #0xFF
  clz     r0, r0
  rsb     r10, r0, #31
  str     r10, [r7, #FW_GIC_ID]

  // Enable SGIs at priority 0, mask all lower-priority interrupts (PMR = 0x10)
  mov     r0, #0
  str     r0, [r9, #(GICD_IPRIORITYR0 + 0x0)]
  str     r0, [r9, #(GICD_IPRIORITYR0 + 0x4)]
  str     r0, [r9, #(GICD_IPRIORITYR0 + 0x8)]
  str     r0, [r9, #(GICD_IPRIORITYR0 + 0xC)]
  movw    r0, #0xFFFF
  str     r0, [r9, #GICD_ISENABLER0]
  mov     r0, #0x10
  str     r0, [r8, #GICC_PMR]
  mov     r0, #1
  str     r0, [r8, #GICC_CTLR]

  mov     r0, #2                        // v6I (G4 Gemini) : CNTKCTL.PL0VCTEN, comme le BSP
  mcr     p15, 0, r0, c14, c1, 0
  isb
  mov     r0, #1
  str     r0, [r7, #FW_STATE]
  dsb

  mov     r4, #0                        // chord hold counter (r4 held MPIDR)

Park:
  ldr     r0, [r7, #MB_PROCESSOR_ID]
  cmp     r0, r10
  beq     Release

  // VolUp (GPX0_2) + VolDown (GPX0_3) chord, both active low on GPX0DAT.
  // This loop keeps running even after the kernel bugchecks and halts, so the
  // recovery reset stays available exactly when the kernel-side chord
  // (halextmct, polled from the MCT interrupt) is dead.  SWRESET is a PMU warm
  // reset that keeps DRAM powered and refreshing, so the persistent log rings
  // survive it without a single lost bit.
  ldr     r0, [r6, #12]                 // GPX0DAT
  ldr     r1, [r0]                      // r1 = live GPIO data
  and     r2, r1, #0xC
  cmp     r2, #0
  addeq   r4, r4, #1                    // both held: count consecutive polls
  movne   r4, #0
  ldr     r2, [r6, #20]                 // CHORD_HOLD_ITERATIONS
  cmp     r4, r2
  blo     ChordDone
  mov     r4, #0
  ldr     r0, [r6, #16]                 // PMU SWRESET
  mov     r2, #1
  str     r2, [r0]
  dsb
  ldr     r3, [r7, #0x82C]              // diagnostics: reset attempts made
  add     r3, r3, #1
  str     r3, [r7, #0x82C]
ChordDone:

  // Diagnostics, visible in the mailbox after a dmem dump (MMU is off, so
  // these are uncached writes): pass counter, last GPX0DAT value seen by this
  // core, and the current chord hold counter.
  ldr     r0, [r7, #0x820]
  add     r0, r0, #1
  str     r0, [r7, #0x820]
  str     r1, [r7, #0x824]
  str     r4, [r7, #0x828]

  // Bounded delay replaces wfi: with the kernel halted nothing wakes the core,
  // so the mailbox and the chord must be polled on every pass regardless of
  // whether any interrupt ever arrives.
  ldr     r2, [r6, #24]                 // PARK_DELAY_ITERATIONS
ParkDelay:
  subs    r2, r2, #1
  bne     ParkDelay

  ldr     r0, [r8, #GICC_IAR]
  movw    r1, #0x3FF
  and     r2, r0, r1
  cmp     r2, r1
  strne   r0, [r8, #GICC_EOIR]
  b       Park

Release:
  ldr     r0, [r8, #GICC_IAR]           // v6I : vider le SGI de reveil avant de rendre le coeur
  movw    r1, #0x3FF
  and     r2, r0, r1
  cmp     r2, r1
  strne   r0, [r8, #GICC_EOIR]
  dmb
  ldr     r11, [r7, #MB_JUMP_ADDRESS]
  cmp     r11, #0
  beq     Park
  str     r11, [r7, #FW_JUMP_SEEN]
  mov     r0, #0
  str     r0, [r7, #MB_JUMP_ADDRESS]
  str     r0, [r7, #(MB_JUMP_ADDRESS + 4)]
  mov     r0, #2
  str     r0, [r7, #FW_STATE]
  dsb
  isb
  mov     r0, r7
  bx      r11

  .align 2
MpParkLiterals:
  .long   0                             // [ 0] MailboxBase
  .long   0                             // [ 4] GICC base
  .long   0                             // [ 8] GICD base
  .long   0                             // [12] GPX0DAT (volume buttons, 0x13400C04)
  .long   0                             // [16] PMU SWRESET (0x10040400)
  .long   0                             // [20] chord hold threshold (polls)
  .long   0                             // [24] park delay iterations
MpParkEnd:
