/** SM-T700 only. One probe per PnP instance, exclusive SPI2 required.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <ntifs.h>
#include <wdf.h>
#include "oslog.h"

#define TRACE_ID(F, ...) do { \
  OsLog ("wm5102test: " F, __VA_ARGS__); \
  DbgPrint ("wm5102test: " F "\n", __VA_ARGS__); \
} while (0)

#define GPIO_LB_PA  0x14000000u  // GPG0
#define GPIO_B_PA   0x14010000u  // GPB1 (SPI2) & GPB2 (HSI2C3)
#define PERIC_PA    0x10020000u
#define SPI2_PA     0x12D40000u
#define HSI2C3_PA   0x12CD0000u
#define BANK_CON    0x080
#define BANK_DAT    0x084
#define BANK_PUD    0x088
#define GPB2_CON    0x0A0u
#define GPB2_PUD    0x0A8u
#define CS_BIT      4u
#define CS_MUX      0xF00u
#define BUS_MUX     0xFF0F0u
#define BUS_SPI2    0x55050u

#define CODEC_LDOENA_BIT   (1u << 1)
#define CODEC_RESET_BIT    (1u << 6)
#define CODEC_DAT_MASK     (CODEC_LDOENA_BIT | CODEC_RESET_BIT)
#define CODEC_LDOENA_CON   (0xFu << 4)
#define CODEC_RESET_CON    (0xFu << 24)
#define CODEC_CON_MASK     (CODEC_LDOENA_CON | CODEC_RESET_CON)
#define CODEC_LDOENA_PUD   (0x3u << 2)
#define CODEC_RESET_PUD    (0x3u << 12)
#define CODEC_PUD_MASK     (CODEC_LDOENA_PUD | CODEC_RESET_PUD)

#define CLK_GATE_IP_PERIC  0x950u
#define HSI2C3_GATE_BIT    (1u << 13)

#define HSI2C_CTL          0x00u
#define HSI2C_FIFO_CTL     0x04u
#define HSI2C_TRAILING_CTL 0x08u
#define HSI2C_INT_ENABLE   0x20u
#define HSI2C_FIFO_STATUS  0x30u
#define HSI2C_TX_DATA      0x34u
#define HSI2C_RX_DATA      0x38u
#define HSI2C_CONF         0x40u
#define HSI2C_AUTO_CONFIG  0x44u
#define HSI2C_TIMEOUT      0x48u
#define HSI2C_TRANS_STATUS 0x50u
#define HSI2C_TIMING_FS1   0x60u
#define HSI2C_TIMING_FS2   0x64u
#define HSI2C_TIMING_FS3   0x68u
#define HSI2C_TIMING_SLA   0x6Cu
#define HSI2C_ADDR         0x70u

#define S2MPS11_I2C_ADDR     0x66u
#define S2MPS11_REG_ID       0x00u
#define S2MPS11_REG_RTC_CTRL 0x0Bu
#define S2MPS11_REG_L2CTRL   0x3Eu

#define SPI_CH      0x00
#define SPI_MODE    0x08
#define SPI_SS      0x0C
#define SPI_IE      0x10
#define SPI_STAT    0x14
#define SPI_TX      0x18
#define SPI_RX      0x1C
#define SPI_COUNT   0x20
#define SPI_CLEAR   0x24
#define SPI_SWAP    0x28
#define SPI_FB      0x2C
#define TX_LEVEL(S) (((S) >> 6) & 127u)
#define RX_LEVEL(S) (((S) >> 15) & 127u)
#define FIFO_ERR    0x3Cu

static PUCHAR
MapPage (ULONG Pa)
{
  PHYSICAL_ADDRESS Addr;

  Addr.QuadPart = Pa;
  return (PUCHAR)MmMapIoSpace (Addr, PAGE_SIZE, MmNonCached);
}

static ULONG
Read32 (PUCHAR Base, ULONG Offset)
{
  return READ_REGISTER_ULONG ((PULONG)(Base + Offset));
}

static VOID
Write32 (PUCHAR Base, ULONG Offset, ULONG Value)
{
  WRITE_REGISTER_ULONG ((PULONG)(Base + Offset), Value);
}

static VOID
Field (PUCHAR Base, ULONG Offset, ULONG Mask, ULONG Value)
{
  Write32 (Base, Offset, (Read32 (Base, Offset) & ~Mask) | (Value & Mask));
}

static VOID
SleepMs (ULONG Ms)
{
  LARGE_INTEGER Interval;

  Interval.QuadPart = -(LONGLONG)Ms * 10000LL;
  (void)KeDelayExecutionThread (KernelMode, FALSE, &Interval);
}

static ULONG
ReadSwitch (PCWSTR Name)
{
  UNICODE_STRING ValName;
  WDFKEY Key = NULL;
  ULONG Val = 0;
  NTSTATUS St;

  St = WdfDriverOpenParametersRegistryKey (WdfGetDriver (), KEY_READ,
                                           WDF_NO_OBJECT_ATTRIBUTES, &Key);
  if (NT_SUCCESS (St) && (Key != NULL)) {
    RtlInitUnicodeString (&ValName, Name);
    if (!NT_SUCCESS (WdfRegistryQueryULong (Key, &ValName, &Val))) {
      Val = 0;
    }
    WdfObjectDelete (Key);
  }
  return Val;
}

static VOID
HsI2c3Init (PUCHAR Cmu, PUCHAR Gpb, PUCHAR H)
{
  ULONG Filter, Temp0, Temp1, Temp2 = 0, Div, SclL, Val, Wait;

  Field (Cmu, CLK_GATE_IP_PERIC, HSI2C3_GATE_BIT, HSI2C3_GATE_BIT);

  // Attendre brievement si une transaction rmi4hid/bcmwifi est en cours sur HSI2C3.
  for (Wait = 0; Wait < 10u; ++Wait) {
    if (Read32 (H, HSI2C_TRANS_STATUS) == 0u) {
      break;
    }
    SleepMs (1);
  }

  Val = Read32 (Gpb, GPB2_CON);
  Val = (Val & ~(0xFFu << 8)) | (0x33u << 8);
  Write32 (Gpb, GPB2_CON, Val);

  Val = Read32 (Gpb, GPB2_PUD);
  Val = (Val & ~(0xFu << 4)) | (0xFu << 4);
  Write32 (Gpb, GPB2_PUD, Val);

  Write32 (H, HSI2C_CTL, Read32 (H, HSI2C_CTL) | (1u << 31));
  Write32 (H, HSI2C_CTL, Read32 (H, HSI2C_CTL) & ~(1u << 31));

  Write32 (H, HSI2C_CONF, Read32 (H, HSI2C_CONF) | (0x7u << 16));
  Write32 (H, HSI2C_CTL, (1u << 0) | (1u << 3));
  Write32 (H, HSI2C_TRAILING_CTL, 0xFu);
  Write32 (H, HSI2C_INT_ENABLE, 0u);

  Filter = (Read32 (H, HSI2C_CONF) >> 16) & 0x7u;
  Temp0  = (66600000u / 400000u) - 8u - (2u * Filter);
  for (Div = 0; Div < 256u; ++Div) {
    Temp1 = Temp0 / (Div + 1u);
    if (Temp1 < 128u) {
      Temp2 = Temp1 - 2u;
      break;
    }
  }
  SclL = Temp2 / 2u;
  Write32 (H, HSI2C_TIMING_FS1, (SclL << 24) | (SclL << 16) | (SclL << 8));
  Write32 (H, HSI2C_TIMING_FS2, ((SclL / 2u) << 24) | (SclL << 8) | SclL);
  Write32 (H, HSI2C_TIMING_FS3, (Div << 16) | Temp2);
  Write32 (H, HSI2C_TIMING_SLA, SclL / 2u);
}

static NTSTATUS
HsI2c3Xfer (PUCHAR H, UCHAR Addr, BOOLEAN IsRead, BOOLEAN Stop, PUCHAR Buf, ULONG Len)
{
  ULONG Ctl, Auto, Fifo, Trans, Idx = 0, Waited = 0;

  Write32 (H, HSI2C_TIMEOUT, Read32 (H, HSI2C_TIMEOUT) & ~(1u << 31));
  Write32 (H, HSI2C_FIFO_CTL, (1u << 0) | (1u << 1) | (0x20u << 16) | (0x20u << 4));

  Ctl = Read32 (H, HSI2C_CTL) & ~((1u << 6) | (1u << 7));
  Ctl |= IsRead ? (1u << 6) : (1u << 7);

  Auto = Read32 (H, HSI2C_AUTO_CONFIG) & ~((1u << 16) | (1u << 17) | 0xFFFFu);
  if (IsRead) { Auto |= (1u << 16); }
  if (Stop)   { Auto |= (1u << 17); }
  Auto |= Len;

  Write32 (H, HSI2C_ADDR, ((ULONG)Addr & 0x7Fu) << 10);
  Write32 (H, HSI2C_CTL, Ctl);
  Write32 (H, HSI2C_AUTO_CONFIG, Auto);
  Write32 (H, HSI2C_AUTO_CONFIG, Auto | (1u << 31));

  if (IsRead) {
    while (Idx < Len) {
      if ((Read32 (H, HSI2C_FIFO_STATUS) & (1u << 24)) == 0u) {
        Buf[Idx++] = (UCHAR)Read32 (H, HSI2C_RX_DATA);
        continue;
      }
      if (Waited++ >= 50000u) {
        return STATUS_IO_TIMEOUT;
      }
      KeStallExecutionProcessor (1);
    }
    return STATUS_SUCCESS;
  }

  while (Idx < Len) {
    if ((Read32 (H, HSI2C_FIFO_STATUS) & 0x7Fu) < 64u) {
      Write32 (H, HSI2C_TX_DATA, Buf[Idx++]);
      continue;
    }
    if (Waited++ >= 50000u) {
      return STATUS_IO_TIMEOUT;
    }
    KeStallExecutionProcessor (1);
  }

  for (Waited = 0; Waited < 50000u; ++Waited) {
    Fifo  = Read32 (H, HSI2C_FIFO_STATUS);
    Trans = Read32 (H, HSI2C_TRANS_STATUS);
    if ((Fifo == 0x01000100u) && ((Trans == 0u) || (!Stop && (Trans == 0x20000u)))) {
      return STATUS_SUCCESS;
    }
    KeStallExecutionProcessor (1);
  }
  return STATUS_IO_TIMEOUT;
}

static NTSTATUS
S2mps11ReadReg (PUCHAR Cmu, PUCHAR Gpb, PUCHAR H, UCHAR Reg, PUCHAR Val)
{
  NTSTATUS St;
  UCHAR Tx = Reg;

  St = HsI2c3Xfer (H, S2MPS11_I2C_ADDR, FALSE, FALSE, &Tx, 1u);
  if (!NT_SUCCESS (St)) {
    HsI2c3Init (Cmu, Gpb, H);
    return St;
  }
  St = HsI2c3Xfer (H, S2MPS11_I2C_ADDR, TRUE, TRUE, Val, 1u);
  if (!NT_SUCCESS (St)) {
    HsI2c3Init (Cmu, Gpb, H);
  }
  return St;
}

static BOOLEAN
CheckPmicLdo2 (PUCHAR Cmu, PUCHAR Gpb, PUCHAR H)
{
  ULONGLONG UptimeMs;
  NTSTATUS StId, StRtc, StL2;
  UCHAR Id = 0, Rtc = 0, L2 = 0;
  ULONG L2En, L2Mv;

  // Garde SMP partage HSI2C3 avec rmi4hid / bcmwifi : attendre >= 25 s post-boot.
  UptimeMs = KeQueryInterruptTime () / 10000ULL;
  if (UptimeMs < 25000ULL) {
    ULONG WaitMs = (ULONG)(25000ULL - UptimeMs);
    TRACE_ID ("PMIC wait %lu ms for HSI2C3 guard (uptime=%llu ms)", WaitMs, UptimeMs);
    SleepMs (WaitMs);
  }

  HsI2c3Init (Cmu, Gpb, H);
  StId  = S2mps11ReadReg (Cmu, Gpb, H, S2MPS11_REG_ID, &Id);
  StRtc = S2mps11ReadReg (Cmu, Gpb, H, S2MPS11_REG_RTC_CTRL, &Rtc);
  StL2  = S2mps11ReadReg (Cmu, Gpb, H, S2MPS11_REG_L2CTRL, &L2);

  L2En = (L2 >> 6) & 3u;
  L2Mv = 800u + 50u * (L2 & 0x3Fu);
  TRACE_ID ("PMIC ID=0x%02x(st=%08lx) RTC_CTRL=0x%02x(st=%08lx) LDO2=0x%02x(st=%08lx en=%lu %lumV)",
            Id, (ULONG)StId, Rtc, (ULONG)StRtc, L2, (ULONG)StL2, L2En, L2Mv);

  if (!NT_SUCCESS (StId) || !NT_SUCCESS (StRtc) || !NT_SUCCESS (StL2) ||
      ((Id != 0x82u) && (Id != 0x83u)) || (L2En == 0u) || (L2Mv < 1700u) || (L2Mv > 1900u)) {
    TRACE_ID ("%s", "POWER=ABORT PMIC/LDO2 check failed (no GPIO/SPI touched)");
    return FALSE;
  }
  return TRUE;
}

static BOOLEAN
Flush (PUCHAR Spi)
{
  ULONG i, s;

  // CS is high. SW_RST is local to SPI2's datapath, no reset GPIO.
  Write32 (Spi, SPI_COUNT, 0);
  Write32 (Spi, SPI_CH, 0);
  Write32 (Spi, SPI_CH, 1u << 5);
  for (i = 0; i < 128; ++i) {
    s = Read32 (Spi, SPI_STAT);
    if (RX_LEVEL (s)) {
      (void)READ_REGISTER_UCHAR (Spi + SPI_RX);
    } else if (!TX_LEVEL (s)) {
      break;
    }
    KeStallExecutionProcessor (1);
  }
  Write32 (Spi, SPI_CH, 0);
  Write32 (Spi, SPI_CLEAR, 0x1F);
  Write32 (Spi, SPI_CLEAR, 0);
  return i < 128;
}

static BOOLEAN
CodecTransfer (PUCHAR Spi, PUCHAR Pins, ULONG Index, ULONG Data, PULONG Result)
{
  // BE32 address, two pad bytes, BE16 data. NULL Result selects write.
  UCHAR frame[8];
  ULONG i, j, s, value = 0;
  BOOLEAN ok = FALSE;

  frame[0] = Result ? 0x80 : 0;
  frame[1] = 0;
  frame[2] = (UCHAR)(Index >> 8);
  frame[3] = (UCHAR)Index;
  frame[4] = frame[5] = 0;
  frame[6] = (UCHAR)(Data >> 8);
  frame[7] = (UCHAR)Data;
  Write32 (Spi, SPI_COUNT, 0x10008);
  for (i = 0; i < 8; ++i) {
    WRITE_REGISTER_UCHAR (Spi + SPI_TX, frame[i]);
  }
  s = Read32 (Spi, SPI_STAT);
  if (TX_LEVEL (s) != 8 || RX_LEVEL (s) || (s & FIFO_ERR)) {
    goto Done;
  }
  Write32 (Spi, SPI_CH, 3);
  Field (Pins, BANK_DAT, CS_BIT, 0);
  KeStallExecutionProcessor (1);
  Write32 (Spi, SPI_SS, 0);
  for (i = 0; i < 2000; ++i) {
    s = Read32 (Spi, SPI_STAT);
    if ((s & FIFO_ERR) || RX_LEVEL (s) > 8) {
      break;
    }
    if (!TX_LEVEL (s) && RX_LEVEL (s) == 8) {
      for (j = 0; j < 8; ++j) {
        value = (value << 8) | READ_REGISTER_UCHAR (Spi + SPI_RX);
      }
      s = Read32 (Spi, SPI_STAT);
      ok = !(s & FIFO_ERR) && !RX_LEVEL (s);
      break;
    }
    KeStallExecutionProcessor (1);
  }

Done:
  Write32 (Spi, SPI_SS, 1);
  KeStallExecutionProcessor (1);
  Field (Pins, BANK_DAT, CS_BIT, CS_BIT);
  if (!Flush (Spi) || !ok) {
    TRACE_ID ("SPI timeout/FIFO reg=%lu status=%08lx", Index, s);
    return FALSE;
  }
  if (Result) *Result = value & 0xFFFF;
  return TRUE;
}

#include "tone.h"

typedef struct {
  ULONG Offset, Mask, Value;
} CLOCK_FIELD;

static VOID
Probe (PUCHAR Cmu, PUCHAR Pins, PUCHAR Spi, PUCHAR ToneLb)
{
  // IP gate first, serial clock off during source and divider changes.
  static const CLOCK_FIELD clocks[] = {
    { 0x950, 1u << 18, 1u << 18 },
    { 0x354, 1u << 28, 0 },
    { 0x254, 7u << 28, 0 },          // XTAL
    { 0x55C, 15u << 28, 0 },         // /1
    { 0x568, 255u << 24, 11u << 24 },// /12
    { 0x354, 1u << 28, 1u << 28 }
  };
  const CLOCK_FIELD *f;
  ULONG saved[RTL_NUMBER_OF (clocks)], n = 0;
  ULONG con, dat, ch = 0, mode = 0, ss, count = 0, swap, fb, s;
  ULONG pass, id, rev, firstId = 0, firstRev = 0;

  while (n < RTL_NUMBER_OF (clocks)) {
    f = &clocks[n];
    saved[n++] = Read32 (Cmu, f->Offset);
    Field (Cmu, f->Offset, f->Mask, f->Value);
    KeStallExecutionProcessor (5);
    if ((Read32 (Cmu, f->Offset) & f->Mask) != f->Value) {
      TRACE_ID ("CMU readback failed at +%03lx", f->Offset);
      goto RestoreClock;
    }
    if (n == 1) {
      ch = Read32 (Spi, SPI_CH);
      mode = Read32 (Spi, SPI_MODE);
      count = Read32 (Spi, SPI_COUNT);
      s = Read32 (Spi, SPI_STAT);
      if ((ch & 0x23) || (mode & 6) || (count & 0x10000) ||
          Read32 (Spi, SPI_IE) || TX_LEVEL (s) || RX_LEVEL (s)) {
        TRACE_ID ("SPI2 busy CH=%lx MODE=%lx CNT=%lx STAT=%lx", ch, mode, count, s);
        goto RestoreClock;
      }
    }
  }

  con = Read32 (Pins, BANK_CON);
  dat = Read32 (Pins, BANK_DAT);
  ss = Read32 (Spi, SPI_SS);
  swap = Read32 (Spi, SPI_SWAP);
  fb = Read32 (Spi, SPI_FB);
  Field (Pins, BANK_DAT, CS_BIT, CS_BIT);
  Field (Pins, BANK_CON, CS_MUX, 0x100);
  Field (Pins, BANK_DAT, CS_BIT, CS_BIT);
  if (!(Read32 (Pins, BANK_DAT) & CS_BIT)) {
    TRACE_ID ("%s", "CS stuck low");
    goto RestorePins;
  }
  Write32 (Spi, SPI_SS, 1);
  Write32 (Spi, SPI_MODE, 0x3FFu << 19);
  Write32 (Spi, SPI_SWAP, 0);
  Write32 (Spi, SPI_FB, 2);
  if (!Flush (Spi)) {
    TRACE_ID ("FIFO init failed STAT=%08lx", Read32 (Spi, SPI_STAT));
    goto RestoreSpi;
  }
  // Never send the read flag with bit swapping or a different word size.
  if (Read32 (Spi, SPI_SWAP) || (Read32 (Spi, SPI_CH) & 0x7F) ||
      (Read32 (Spi, SPI_MODE) & 0x60060006u) || Read32 (Spi, SPI_SS) != 1) {
    TRACE_ID ("%s", "SPI2 mode readback failed");
    goto RestoreSpi;
  }
  Field (Pins, BANK_CON, BUS_MUX, BUS_SPI2);
  if ((Read32 (Pins, BANK_CON) & (BUS_MUX | CS_MUX)) != (BUS_SPI2 | 0x100)) {
    TRACE_ID ("GPB1 mux failed CON=%08lx", Read32 (Pins, BANK_CON));
    goto RestoreSpi;
  }
  for (pass = 1; pass <= 2; ++pass) {
    if (!CodecTransfer (Spi, Pins, 0, 0, &id) || !CodecTransfer (Spi, Pins, 1, 0, &rev)) {
      TRACE_ID ("ID=ERROR REV=ERROR pass=%lu", pass);
      goto RestoreSpi;
    }
    TRACE_ID ("ID=0x%04lx REV=0x%04lx pass=%lu", id, rev, pass);
    if (pass == 1) {
      firstId = id;
      firstRev = rev;
    } else if (firstId != id || firstRev != rev) {
      TRACE_ID ("%s", "unstable ID/REV");
    } else if (id != 0x5102 || rev == 0xFFFF) {
      TRACE_ID ("%s", "unexpected reply, check power/reset and SPI");
    } else {
      TRACE_ID ("WM5102 stable, revision=%lu", rev & 255u);
      if (ToneLb && rev == 2) {
        StartTone (Spi, Pins, ToneLb, Cmu);
      } else if (ToneLb) {
        TRACE_ID ("A3 unsupported REV=%04lx", rev);
      }
    }
  }

RestoreSpi:
  Field (Pins, BANK_CON, BUS_MUX, con);
  Write32 (Spi, SPI_FB, fb);
  Write32 (Spi, SPI_SWAP, swap);
  Write32 (Spi, SPI_MODE, mode);
  Write32 (Spi, SPI_COUNT, count);
  Write32 (Spi, SPI_CH, ch);
  Write32 (Spi, SPI_SS, ss);
RestorePins:
  Field (Pins, BANK_CON, CS_MUX, con);
  Field (Pins, BANK_DAT, CS_BIT, dat);
RestoreClock:
  while (n) {
    --n;
    f = &clocks[n];
    Field (Cmu, f->Offset, f->Mask, saved[n]);
    KeStallExecutionProcessor (5);
  }
}

typedef struct {
  BOOLEAN Ran;
} PROBE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (PROBE_CONTEXT, GetProbeContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeAdd;
EVT_WDF_DEVICE_D0_ENTRY ProbeD0;
EVT_WDF_DRIVER_UNLOAD ProbeUnload;

NTSTATUS
ProbeD0 (WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
  PROBE_CONTEXT *ctx = GetProbeContext (Device);
  PUCHAR lb = NULL, pins = NULL, cmu = NULL, spi = NULL, hsi2c3 = NULL;
  ULONG powerOn, playTone, con, dat, pud, curDat;

  UNREFERENCED_PARAMETER (PreviousState);
  if (ctx->Ran) {
    return STATUS_SUCCESS;
  }
  ctx->Ran = TRUE;

  powerOn = ReadSwitch (L"PowerOn");
  playTone = ReadSwitch (L"PlayTone");
  TRACE_ID ("D0 PowerOn=%lu PlayTone=%lu", powerOn, playTone);

  lb = MapPage (GPIO_LB_PA);
  if (!lb) {
    TRACE_ID ("%s", "D0 GPG0 map failed");
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  if (powerOn == 0u) {
    con = Read32 (lb, BANK_CON);
    dat = Read32 (lb, BANK_DAT);
    MmUnmapIoSpace (lb, PAGE_SIZE);
    TRACE_ID ("D0 GPG0 CON=%08lx DAT=%08lx LDOENA=%lu /RESET=%lu",
              con, dat, (dat >> 1) & 1u, (dat >> 6) & 1u);
    if ((dat & 0x42) != 0x42) {
      TRACE_ID ("%s", "ID=SKIP REV=SKIP possible power off or reset asserted");
      return STATUS_SUCCESS;
    }

    pins = MapPage (GPIO_B_PA);
    cmu = MapPage (PERIC_PA);
    spi = MapPage (SPI2_PA);
    if (pins && cmu && spi) {
      Probe (cmu, pins, spi, NULL);
    } else {
      TRACE_ID ("%s", "SPI2/CMU/GPB1 map failed");
    }
    if (spi) MmUnmapIoSpace (spi, PAGE_SIZE);
    if (cmu) MmUnmapIoSpace (cmu, PAGE_SIZE);
    if (pins) MmUnmapIoSpace (pins, PAGE_SIZE);
    return (pins && cmu && spi) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
  }

  pins   = MapPage (GPIO_B_PA);
  cmu    = MapPage (PERIC_PA);
  spi    = MapPage (SPI2_PA);
  hsi2c3 = MapPage (HSI2C3_PA);
  if (!pins || !cmu || !spi || !hsi2c3) {
    TRACE_ID ("%s", "SPI2/CMU/GPB/HSI2C3 map failed");
    if (hsi2c3) MmUnmapIoSpace (hsi2c3, PAGE_SIZE);
    if (spi) MmUnmapIoSpace (spi, PAGE_SIZE);
    if (cmu) MmUnmapIoSpace (cmu, PAGE_SIZE);
    if (pins) MmUnmapIoSpace (pins, PAGE_SIZE);
    MmUnmapIoSpace (lb, PAGE_SIZE);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  if (!CheckPmicLdo2 (cmu, pins, hsi2c3)) {
    goto UnmapAll;
  }

  con = Read32 (lb, BANK_CON);
  dat = Read32 (lb, BANK_DAT);
  pud = Read32 (lb, BANK_PUD);
  TRACE_ID ("D0 GPG0 pre CON=%08lx DAT=%08lx PUD=%08lx LDOENA=%lu /RESET=%lu",
            con, dat, pud, (dat >> 1) & 1u, (dat >> 6) & 1u);

  // 1. Maintenir /RESET=0 en sortie (sans pull), puis preparer et lever LDOENA=1 (GPG0(1)).
  Field (lb, BANK_DAT, CODEC_RESET_BIT, 0u);
  Field (lb, BANK_PUD, CODEC_RESET_PUD, 0u);
  Field (lb, BANK_CON, CODEC_RESET_CON, 0x1u << 24);

  Field (lb, BANK_DAT, CODEC_LDOENA_BIT, 0u);
  Field (lb, BANK_PUD, CODEC_LDOENA_PUD, 0u);
  Field (lb, BANK_CON, CODEC_LDOENA_CON, 0x1u << 4);
  Field (lb, BANK_DAT, CODEC_LDOENA_BIT, CODEC_LDOENA_BIT);

  curDat = Read32 (lb, BANK_DAT);
  if ((curDat & CODEC_DAT_MASK) != CODEC_LDOENA_BIT) {
    TRACE_ID ("GPG0 LDOENA readback failed DAT=%08lx", curDat);
    goto RestoreGpg0;
  }

  // 2. Attente stabilisation LDO1 interne (arizona-ldo1: enable_time = 1500 us -> marge 5 ms).
  SleepMs (5);

  // 3. Relacher /RESET=1 (GPG0(6)), puis attendre boot interne WM5102 (arizona-core: msleep(1) -> 5 ms).
  Field (lb, BANK_DAT, CODEC_RESET_BIT, CODEC_RESET_BIT);
  curDat = Read32 (lb, BANK_DAT);
  TRACE_ID ("GPG0 on CON=%08lx DAT=%08lx LDOENA=%lu /RESET=%lu",
            Read32 (lb, BANK_CON), curDat, (curDat >> 1) & 1u, (curDat >> 6) & 1u);
  if ((curDat & CODEC_DAT_MASK) != CODEC_DAT_MASK) {
    TRACE_ID ("GPG0 /RESET readback failed DAT=%08lx", curDat);
    goto RestoreGpg0;
  }
  SleepMs (5);

  // Only a freshly reset, power-checked device may enter the speaker test.
  Probe (cmu, pins, spi, powerOn == 1 && playTone == 1 ? lb : NULL);

RestoreGpg0:
  Field (lb, BANK_DAT, CODEC_RESET_BIT, 0u);
  SleepMs (1);
  Field (lb, BANK_DAT, CODEC_LDOENA_BIT, 0u);
  SleepMs (1);
  Field (lb, BANK_CON, CODEC_CON_MASK, con);
  Field (lb, BANK_DAT, CODEC_DAT_MASK, dat);
  Field (lb, BANK_PUD, CODEC_PUD_MASK, pud);
  TRACE_ID ("GPG0 restored CON=%08lx DAT=%08lx",
            Read32 (lb, BANK_CON), Read32 (lb, BANK_DAT));

UnmapAll:
  MmUnmapIoSpace (hsi2c3, PAGE_SIZE);
  MmUnmapIoSpace (spi, PAGE_SIZE);
  MmUnmapIoSpace (cmu, PAGE_SIZE);
  MmUnmapIoSpace (pins, PAGE_SIZE);
  MmUnmapIoSpace (lb, PAGE_SIZE);
  return STATUS_SUCCESS;
}

NTSTATUS
ProbeAdd (WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
  WDF_PNPPOWER_EVENT_CALLBACKS power;
  WDF_OBJECT_ATTRIBUTES attr;
  WDFDEVICE device;
  NTSTATUS status;

  UNREFERENCED_PARAMETER (Driver);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&power);
  power.EvtDeviceD0Entry = ProbeD0;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &power);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&attr, PROBE_CONTEXT);
  attr.ExecutionLevel = WdfExecutionLevelPassive;
  status = WdfDeviceCreate (&Init, &attr, &device);
  TRACE_ID ("DeviceAdd=%08lx", (ULONG)status);
  return status;
}

static VOID
CloseLog (VOID)
{
  if (mOsLog) {
    MmUnmapIoSpace ((PVOID)mOsLog, OS_LOG_SIZE);
    mOsLog = NULL;
  }
}

VOID
ProbeUnload (WDFDRIVER Driver)
{
  UNREFERENCED_PARAMETER (Driver);
  CloseLog ();
}

NTSTATUS
DriverEntry (PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
  WDF_DRIVER_CONFIG config;
  NTSTATUS status;

  OsLogInit ();
  WDF_DRIVER_CONFIG_INIT (&config, ProbeAdd);
  config.EvtDriverUnload = ProbeUnload;
  status = WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                            &config, WDF_NO_HANDLE);
  TRACE_ID ("DriverEntry=%08lx", (ULONG)status);
  if (!NT_SUCCESS (status)) {
    CloseLog ();
  }
  return status;
}
