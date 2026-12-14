/** @file
  SDIO & Broadcom BCM4354 hardware/protocol constants for Milestones J1 & J2.

  References:
    - SD Physical Layer / SDIO Simplified Specification (CMD0/3/5/7/52/53, CCCR, CIS)
    - Linux mainline drivers/net/wireless/broadcom/brcm80211/brcmfmac/{sdio.h,sdio.c,bcmsdh.c,chip.c}

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __BCM4354_J1_H__
#define __BCM4354_J1_H__

#include <ntddk.h>

//
// SD / SDIO command indices and response formats
//
#define SD_CMD_GO_IDLE_STATE        0
#define SD_CMD_SEND_RELATIVE_ADDR   3
#define SDIO_CMD_SEND_OP_COND       5
#define SD_CMD_SELECT_CARD          7
#define SDIO_CMD_RW_DIRECT          52
#define SDIO_CMD_RW_EXTENDED        53

//
// SDIO R4 (CMD5) & R5 (CMD52/CMD53) fields
//
#define SDIO_R4_READY               (1u << 31)
#define SDIO_R4_FUNC_COUNT(r)       (((r) >> 28) & 0x7u)
#define SDIO_R4_MEM_PRESENT         (1u << 27)
#define SDIO_R4_OCR_MASK            0x00FFFFFFu
#define SDIO_OCR_3V2_3V4            0x00300000u

#define SDIO_R5_ERR_FLAGS           0xCB00u  // CRC, illegal cmd, error, fn, out-of-range
#define SDIO_R5_DATA(r)             ((UCHAR)((r) & 0xFFu))

//
// CMD52 / CMD53 argument builders
//
#define SDIO_CMD52_ARG(Write, Func, Raw, Addr, Data) \
  (((ULONG)((Write) ? 1u : 0u) << 31) |              \
   ((ULONG)((Func) & 0x7u) << 28) |                  \
   ((ULONG)((Raw) ? 1u : 0u) << 27) |                \
   ((ULONG)((Addr) & 0x1FFFFu) << 9) |               \
   ((ULONG)((Data) & 0xFFu)))

#define SDIO_CMD53_ARG(Write, Func, BlockMode, IncAddr, Addr, Count) \
  (((ULONG)((Write) ? 1u : 0u) << 31) |                              \
   ((ULONG)((Func) & 0x7u) << 28) |                                  \
   ((ULONG)((BlockMode) ? 1u : 0u) << 27) |                          \
   ((ULONG)((IncAddr) ? 1u : 0u) << 26) |                            \
   ((ULONG)((Addr) & 0x1FFFFu) << 9) |                               \
   ((ULONG)((Count) & 0x1FFu)))

//
// SDIO Function 0 CCCR, FBR & CIS offsets
//
#define SDIO_CCCR_CCCR_REV          0x00u
#define SDIO_CCCR_SD_REV            0x01u
#define SDIO_CCCR_IOEx              0x02u
#define SDIO_CCCR_IORx              0x03u
#define SDIO_CCCR_IENx              0x04u
#define SDIO_CCCR_INTx              0x05u
#define SDIO_CCCR_ABORT             0x06u
#define SDIO_CCCR_BUS_IF            0x07u
#define SDIO_CCCR_CAPS              0x08u
#define SDIO_CCCR_CIS_PTR0          0x09u
#define SDIO_CCCR_CIS_PTR1          0x0Au
#define SDIO_CCCR_CIS_PTR2          0x0Bu
#define SDIO_CCCR_SPEED             0x13u

#define SDIO_BUS_WIDTH_MASK         0x03u
#define SDIO_BUS_WIDTH_4BIT         0x02u

#define SDIO_FBR_BLKSIZE(fn)        (((ULONG)(fn) * 0x100u) + 0x10u)

#define SDIO_FUNC1_MASK             (1u << 1)
#define SDIO_FUNC2_MASK             (1u << 2)
#define SDIO_ABORT_RESET            (1u << 3)

#define SDIO_CISTPL_NULL            0x00u
#define SDIO_CISTPL_MANFID          0x20u
#define SDIO_CISTPL_END             0xFFu

//
// Broadcom SDIO Function 1 SiliconBackplane (SB) registers (brcmfmac/sdio.h)
//
#define SBSDIO_FUNC1_SBADDRLOW      0x1000Au
#define SBSDIO_FUNC1_SBADDRMID      0x1000Bu
#define SBSDIO_FUNC1_SBADDRHIGH     0x1000Cu
#define SBSDIO_FUNC1_FRAMECTRL      0x1000Du
#define SBSDIO_FUNC1_CHIPCLKCSR     0x1000Eu
#define SBSDIO_FUNC1_SDIOPULLUP     0x1000Fu

#define SBSDIO_FORCE_ALP            0x01u
#define SBSDIO_FORCE_HT             0x02u
#define SBSDIO_FORCE_ILP            0x04u
#define SBSDIO_ALP_AVAIL_REQ        0x08u
#define SBSDIO_HT_AVAIL_REQ         0x10u
#define SBSDIO_FORCE_HW_CLKREQ_OFF  0x20u
#define SBSDIO_ALP_AVAIL            0x40u
#define SBSDIO_HT_AVAIL             0x80u

#define SBSDIO_SB_OFT_ADDR_MASK     0x07FFFu
#define SBSDIO_SB_WINDOW_MASK       0xFFFF8000u
#define SBSDIO_SB_ACCESS_2_4B_FLAG  0x08000u

#define SI_ENUM_BASE                0x18000000u

#define BRCM_SDIO_VENDOR_ID         0x02D0u
#define BCM4354_CHIP_ID             0x4354u

//
// Broadcom DMP EROM & BCMA core discovery/control (brcmfmac/chip.c)
//
#define CC_EROMPTR                  0xFCu

#define DMP_DESC_MASK               0x0Fu
#define DMP_DESC_COMPONENT          0x01u
#define DMP_DESC_MASTER_PORT        0x03u
#define DMP_DESC_ADDRESS            0x05u
#define DMP_DESC_EOT                0x0Fu

#define DMP_COMP_PARTNUM_SHIFT      8u
#define DMP_COMP_PARTNUM_MASK       0x0FFF00u
#define DMP_COMP_REVISION_SHIFT     24u

#define DMP_ADDR_SLAVE_SHIFT        6u
#define DMP_ADDR_SLAVE_MASK         (0x3u << DMP_ADDR_SLAVE_SHIFT)
#define DMP_SLAVE_TYPE_SLAVE        0u
#define DMP_SLAVE_TYPE_SWRAP        2u
#define DMP_SLAVE_TYPE_MWRAP        3u
#define DMP_ADDR_SIZE_SHIFT         4u
#define DMP_ADDR_SIZE_MASK          (0x3u << DMP_ADDR_SIZE_SHIFT)
#define DMP_ADDR_SIZE_4K            0u
#define DMP_ADDR_SIZE_8K            1u
#define DMP_ADDR_SIZE_16K           2u
#define DMP_ADDR_SIZE_DESC          3u
#define DMP_ADDR_BASE_MASK          0xFFFFF000u

#define BCMA_CORE_CHIPCOMMON        0x800u
#define BCMA_CORE_80211             0x812u
#define BCMA_CORE_SDIO_DEV          0x829u
#define BCMA_CORE_ARM_CR4           0x83Eu

#define BCMA_IOCTL                  0x0408u
#define BCMA_RESET_CTL              0x0800u
#define BCMA_IOCTL_CLK              0x0001u
#define BCMA_IOCTL_FGC              0x0002u
#define ARMCR4_BCMA_IOCTL_CPUHALT   0x0020u
#define BCMA_RESET_CTL_RESET        0x0001u

//
// ARM CR4 core TCM sizing & BCM4354 fallback RAM layout
//
#define ARMCR4_CAP                  0x0004u
#define ARMCR4_BANKIDX              0x0040u
#define ARMCR4_BANKINFO             0x0044u
#define ARMCR4_TCBANB_MASK          0x000Fu
#define ARMCR4_TCBBNB_MASK          0x00F0u
#define ARMCR4_BSZ_MASK             0x007Fu
#define ARMCR4_BLK_1K_MASK          0x0200u

#define BCM4354_RAM_BASE            0x00180000u
#define BCM4354_RAM_SIZE_FALLBACK   0x000C0000u  // 768 KiB

//
// SDIO Device core & sdpcm_shared (brcmfmac/sdio.c)
//
#define SDIO_REG_INTSTATUS          0x0020u
#define SDPCM_SHARED_VERSION_MASK   0x00FFu
#define SDPCM_SHARED_ASSERT_BUILT   0x0010u

typedef struct _BCMF_SDPCM_SHARED {
  ULONG  Flags;
  ULONG  TrapAddr;
  ULONG  AssertExpAddr;
  ULONG  AssertFileAddr;
  ULONG  AssertLine;
  ULONG  ConsoleAddr;
  ULONG  MsgTraceAddr;
  UCHAR  Tag[32];
  ULONG  BrptAddr;
} BCMF_SDPCM_SHARED;

typedef struct _BCMF_RTE_CONSOLE {
  ULONG  VconsIn;
  ULONG  VconsOut;
  ULONG  LogBuf;
  ULONG  LogBufSize;
  ULONG  LogIdx;
  ULONG  LogBufCompat;
} BCMF_RTE_CONSOLE;

#endif // __BCM4354_J1_H__
