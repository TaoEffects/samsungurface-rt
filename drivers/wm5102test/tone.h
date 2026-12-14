/** A3, SM-T700 only. Included once by wm5102test.c.
    Register data and provenance in docs/equipe/codex/2026-12-14-a3-premier-son.md.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
typedef struct {
  PUCHAR Spi, Pins, Lb, Cmu;
  PUCHAR Pmu, Aud, Iis, Gpz;
  ULONG Debug, Option, Stop, Reset, Sys, Ret, Src, Div, Gate, Mux, Con, Mod;
  ULONG Frames, Ticks, Underruns, EndCon, EndFic, Thermal;
  BOOLEAN EpllAdded, Requested, BusSaved, IisSaved, MuxSaved, DebugSaved;
} TONE;

#define MAU_CFG    0x40E0
#define MAU_STAT   0x40E4
#define MAU_OPT    0x40E8
#define EPLL_CTL   0x130
#define CLK_DEBUG  0xA00
#define TX_FULL    (1u << 8)
#define TX_EMPTY   (1u << 10)
#define TX_STARVED (1u << 17)
#define IIS_IDLE   0x80000000u
#define IIS_MODE   0x1800u  // CDCLK input, slave, I2S TX, 16-bit, 32fs
#define TXD        0x10

static BOOLEAN
WaitBits (PUCHAR Base, ULONG Offset, ULONG Mask, ULONG Target)
{
  ULONG i;
  for (i = 0; i < 2000; ++i) {
    if ((Read32 (Base, Offset) & Mask) == Target) return TRUE;
    KeStallExecutionProcessor (5);
  }
  TRACE_ID ("timeout +%lx value=%08lx wanted=%lx", Offset, Read32 (Base, Offset), Target);
  return FALSE;
}

static BOOLEAN
AudioOn (TONE *t)
{
  PHYSICAL_ADDRESS pa;
  ULONG state, pll;
  PUCHAR p;

  pa.QuadPart = 0x10040000;
  t->Pmu = p = (PUCHAR)MmMapIoSpace (pa, 0x5000, MmNonCached);
  t->Aud = MapPage (0x03810000);
  t->Iis = MapPage (0x03830000);
  t->Gpz = MapPage (0x03860000);
  if (!p || !t->Aud || !t->Iis || !t->Gpz) return FALSE;

  state = Read32 (p, MAU_STAT);
  pll = Read32 (t->Cmu, EPLL_CTL);
  TRACE_ID ("MAU_STATUS=%08lx CFG=%08lx EPLL=%08lx", state, Read32 (p, MAU_CFG), pll);
  if (state == MAXULONG || (state & 7) != (Read32 (p, MAU_CFG) & 7)) return FALSE;
  if ((state & 7) == 0) {
    // Only switch on a previously configured EPLL. No rate or voltage changes.
    if (!(pll & 0x01FF0000) || !(pll & 0x3F00) || pll == MAXULONG) return FALSE;
    if (!(pll & (1u << 31))) {
      t->EpllAdded = TRUE;
      Field (t->Cmu, EPLL_CTL, 1u << 31, 1u << 31);
    }
    KeStallExecutionProcessor (50);
    KeStallExecutionProcessor (50);
    if (!WaitBits (t->Cmu, EPLL_CTL, 0xA0000000, 0xA0000000)) return FALSE;
    t->Option = Read32 (p, MAU_OPT);
    t->Stop = Read32 (p, 0x1494);
    t->Reset = Read32 (p, 0x1594);
    t->Sys = Read32 (p, 0x14D4);
    t->Ret = Read32 (p, 0x1204);
    t->Requested = TRUE;
    Write32 (p, MAU_OPT, 2);
    Write32 (p, 0x1494, 0);
    Write32 (p, 0x1594, 0);
    Write32 (p, 0x14D4, 1);
    Field (p, MAU_CFG, 7, 7);
    if (!WaitBits (p, MAU_STAT, 7, 7)) return FALSE;
    Write32 (p, 0x3028, 1u << 28);  // release pad retention
  } else if ((state & 7) != 7) {
    return FALSE;
  }

  // XTAL on AUDSS avoids assuming a particular inherited EPLL frequency.
  t->Src = Read32 (t->Aud, 0);
  t->Div = Read32 (t->Aud, 4);
  t->Gate = Read32 (t->Aud, 8);
  TRACE_ID ("MAU on AUDSS src=%lx div=%lx gate=%lx", t->Src, t->Div, t->Gate);
  if (t->Gate == MAXULONG || t->Src == MAXULONG || t->Div == MAXULONG) return FALSE;
  t->BusSaved = TRUE;
  Field (t->Aud, 8, 0x4C, 0x4C);
  if (!WaitBits (t->Aud, 8, 0x4C, 0x4C)) return FALSE;
  t->Con = Read32 (t->Iis, 0);
  if ((t->Con & 0x40007) || (Read32 (t->Iis, 8) & 0x7F00)) {
    TRACE_ID ("I2S0 busy CON=%08lx", t->Con);
    return FALSE;
  }
  Field (t->Aud, 0, 0xD, 0);
  if (!WaitBits (t->Aud, 0, 0xD, 0)) return FALSE;
  Field (t->Aud, 4, 0xFFF, 0);
  if (!WaitBits (t->Aud, 4, 0xFFF, 0)) return FALSE;
  t->Debug = Read32 (p, CLK_DEBUG);
  t->DebugSaved = TRUE;
  Field (p, CLK_DEBUG, 0x1F01, 0x1000);
  if (!WaitBits (p, CLK_DEBUG, 0x1F01, 0x1000)) return FALSE;
  t->Mod = Read32 (t->Iis, 4);
  t->IisSaved = TRUE;
  Write32 (t->Iis, 0, IIS_IDLE | TX_STARVED);
  Write32 (t->Iis, 4, IIS_MODE);
  Write32 (t->Iis, 8, 0x8000);
  KeStallExecutionProcessor (5);
  Write32 (t->Iis, 8, 0);
  if (Read32 (t->Iis, 4) != IIS_MODE || (Read32 (p, MAU_STAT) & 7) != 7) return FALSE;
  t->Mux = Read32 (t->Gpz, 0);
  t->MuxSaved = TRUE;
  Field (t->Gpz, 0, 0x0FFFFFFF, 0x02222222);
  TRACE_ID ("CLKOUT=%lx GPZ=%lx I2S0 MOD=%lx", Read32 (p, CLK_DEBUG),
            Read32 (t->Gpz, 0), Read32 (t->Iis, 4));
  return (Read32 (t->Gpz, 0) & 0x0FFFFFFF) == 0x02222222;
}

static BOOLEAN
AudioOff (TONE *t)
{
  BOOLEAN restored = TRUE;
  PUCHAR p = t->Pmu;
  if (t->BusSaved && (Read32 (p, MAU_STAT) & 7) != 7) {
    TRACE_ID ("%s", "MAU lost, skipping inaccessible audio registers");
    restored = FALSE;
  } else if (t->BusSaved) {
    if (t->IisSaved) {
      Write32 (t->Iis, 0, IIS_IDLE | TX_STARVED);
      Write32 (t->Iis, 8, 0x8000);
      KeStallExecutionProcessor (5);
      Write32 (t->Iis, 8, 0);
      if (t->MuxSaved) Field (t->Gpz, 0, 0x0FFFFFFF, t->Mux);
      Write32 (t->Iis, 4, t->Mod);
      Write32 (t->Iis, 0, t->Con);
    }
    Field (t->Aud, 4, 0xFFF, t->Div);
    Field (t->Aud, 0, 0xD, t->Src);
    Field (t->Aud, 8, 0x4C, t->Gate);
  }
  if (t->DebugSaved) Field (p, CLK_DEBUG, 0x1F01, t->Debug);
  if (t->Requested) {
    Write32 (p, 0x1204, 0);
    Field (p, MAU_CFG, 7, 0);
    if (!WaitBits (p, MAU_STAT, 7, 0)) {
      TRACE_ID ("%s", "MAU off timeout, retaining EPLL");
      restored = FALSE;
      goto Unmap;
    }
    Write32 (p, 0x1204, t->Ret);
    Write32 (p, 0x14D4, t->Sys);
    Write32 (p, 0x1594, t->Reset);
    Write32 (p, 0x1494, t->Stop);
    Write32 (p, MAU_OPT, t->Option);
  }
  if (t->EpllAdded) Field (t->Cmu, EPLL_CTL, 1u << 31, 0);
Unmap:
  if (p) MmUnmapIoSpace (p, 0x5000);
  if (t->Gpz) MmUnmapIoSpace (t->Gpz, PAGE_SIZE);
  if (t->Iis) MmUnmapIoSpace (t->Iis, PAGE_SIZE);
  if (t->Aud) MmUnmapIoSpace (t->Aud, PAGE_SIZE);
  return restored;
}

typedef struct { USHORT Reg, Data; } CODEC_PAIR;

static BOOLEAN
GetReg (TONE *t, ULONG Reg, PULONG Value)
{
  return CodecTransfer (t->Spi, t->Pins, Reg, 0, Value) && *Value != 0xFFFF;
}

static BOOLEAN
PutReg (TONE *t, ULONG Reg, ULONG Data)
{
  return CodecTransfer (t->Spi, t->Pins, Reg, Data, NULL);
}

static BOOLEAN
ExpectReg (TONE *t, ULONG Reg, ULONG Mask, ULONG Expected, ULONG Attempts)
{
  ULONG v = 0;
  while (Attempts--) {
    if (!GetReg (t, Reg, &v)) break;
    if ((v & Mask) == Expected) return TRUE;
    if (Attempts) SleepMs (1);
  }
  TRACE_ID ("reg %04lx got=%04lx mask=%04lx expected=%04lx", Reg, v, Mask, Expected);
  return FALSE;
}

static BOOLEAN
Pairs (TONE *t, const CODEC_PAIR *List, ULONG Count, BOOLEAN Verify)
{
  ULONG i;
  for (i = 0; i < Count; ++i) {
    if (!PutReg (t, List[i].Reg, List[i].Data)) return FALSE;
    // Claude 14/12 : bit 15 des registres de mixage (0x600-0x7FF) = etat en
    // lecture seule (mixeur actif), ex. 0x6B0 relu 0x8020 pour 0x0020.
    if (Verify && !ExpectReg (t, List[i].Reg,
                              ((List[i].Reg & 0xF00) == 0x600 || (List[i].Reg & 0xF00) == 0x700) ? 0x7FFF : 0xFFFF,
                              List[i].Data, 1)) return FALSE;
  }
  return TRUE;
}

static BOOLEAN
CodecBoot (TONE *t)
{
  // Register/value facts from wm5102-tables.c and wm5102.c (rev 2 only).
  static const CODEC_PAIR revB[] = {
    {0x19,1}, {0x80,3}, {0x81,0xE022}, {0x410,0x6080}, {0x418,0xA080},
    {0x420,0xA080}, {0x428,0xE000}, {0x442,0x3F0A}, {0x443,0xDC1F},
    {0x4B0,0x66}, {0x458,11}, {0x212,0}, {0x171,0}, {0x35E,12},
    {0x2D4,0}, {0x4DC,0x900}, {0x80,0}
  };
  static const CODEC_PAIR fll[] = {
    {0x175,8}, {0x173,24}, {0x174,125}, {0x176,0x40}, {0x179,16},
    {0x172,0x8008}, {0x181,0}, {0x187,1}, {0x171,1}
  };
  static const CODEC_PAIR post[] = {
    {0x3081,0x8FE}, {0x3083,0xED}, {0x30C1,0x8FE}, {0x30C3,0xED},
    {0x3125,0xA03}, {0x3127,0xA03}, {0x3129,0xA03}
  };
  ULONG r, sys, oldFll, seq, raw;
  BOOLEAN ok;

  if (!GetReg (t, 0x19, &seq) || !GetReg (t, 0xD23, &raw)) return FALSE;
  TRACE_ID ("BOOT_DONE=%lu D23=%04lx seq19=%04lx", (raw >> 8) & 1, raw, seq);
  if (!(seq & 1)) {
    if (!ExpectReg (t, 0xD23, 0x100, 0x100, 10) || !PutReg (t, 0xD04, 0x100)) return FALSE;
    TRACE_ID ("%s", "BOOT_DONE confirmed");
  }
  if (!Pairs (t, revB, RTL_NUMBER_OF (revB), FALSE)) {
    PutReg (t, 0x80, 0);
    return FALSE;
  }
  if (!ExpectReg (t, 0x428, 0xFFFF, 0xE000, 1)) return FALSE;
  for (r = 0x462; r <= 0x47E; r += 2) {
    if (!PutReg (t, r, 0xC00)) return FALSE;
  }
  TRACE_ID ("%s", "revB + wm5102t_pwr_4 sent");
  if (!GetReg (t, 0x101, &sys) || !GetReg (t, 0x171, &oldFll) ||
      (sys & 0x40) || oldFll) return FALSE;
  ok = PutReg (t, 0x171, 3) && ExpectReg (t, 0xD23, 1, 1, 25);
  if (ok) {
    TRACE_ID ("%s", "freerun CLOCK_OK, WSEQ 160");
    ok = PutReg (t, 0x101, 0x144) && PutReg (t, 0x16, 0x6A0);
    if (ok) {
      SleepMs (1);
      ok = ExpectReg (t, 0x17, 0x200, 0, 10);
    }
    if (!ok) PutReg (t, 0x16, 0x800);
  }
  if (!PutReg (t, 0x101, sys)) ok = FALSE;
  if (!PutReg (t, 0x171, oldFll)) ok = FALSE;
  if (!ok || !ExpectReg (t, 0xD23, 1, 0, 10)) return FALSE;
  TRACE_ID ("%s", "WSEQ idle, FLL1 MCLK1 /2 N=8+24/125 /4");
  if (!Pairs (t, fll, RTL_NUMBER_OF (fll), FALSE) ||
      !ExpectReg (t, 0xD23, 1, 1, 50) || !ExpectReg (t, 0xD21, 4, 4, 50)) return FALSE;
  TRACE_ID ("%s", "FLL1 CLOCK_OK + LOCK");
  if (!PutReg (t, 0x102, 3) || !PutReg (t, 0x101, 0x244) ||
      !ExpectReg (t, 0x101, 0xFFFF, 0x244, 1) ||
      !ExpectReg (t, 0x102, 31, 3, 1)) return FALSE;
  return Pairs (t, post, RTL_NUMBER_OF (post), FALSE);
}

static BOOLEAN
Healthy (TONE *t, BOOLEAN Log)
{
  ULONG v;
  if (!GetReg (t, 0xD21, &v)) {
    t->Thermal = 0xFFFF;
    return FALSE;
  }
  // D21 includes SPK_SHUTDOWN, WARN, over/underclock and live FLL1 lock.
  t->Thermal = v;
  if (Log) TRACE_ID ("thermal/clock D21=%04lx", v);
  return (v & 0xC066) == 4;
}

static BOOLEAN
Volume (TONE *t, BOOLEAN Mute)
{
  ULONG vol = (Mute ? 0x100 : 0) | 0x5C;  // -18 dB
  return PutReg (t, 0x429, vol) && PutReg (t, 0x42D, vol | 0x200) &&
         ExpectReg (t, 0x429, 0x1FF, vol, 1) && ExpectReg (t, 0x42D, 0x1FF, vol, 1);
}

static BOOLEAN
Route (TONE *t)
{
  static const CODEC_PAIR path[] = {
    {0x519,0}, {0x51A,0}, {0x500,0x2B}, {0x501,9}, {0x502,1}, {0x503,0},
    {0x504,2}, {0x505,32}, {0x506,32}, {0x507,0x1010}, {0x508,0x1010},
    {0x511,0}, {0x512,1}, {0x51A,3}, {0x409,0x22},
    {0x6B1,0x80}, {0x6B9,0x80}, {0x6B0,0x20}, {0x6B8,0x21}
  };
  ULONG i, status = 0;
  TRACE_ID ("%s", "SYSCLK/post revB sent, AIF1 master 48k stereo S16");
  if (!ExpectReg (t, 0x400, 0xFFFF, 0, 1) || !Volume (t, TRUE) ||
      !Pairs (t, path, RTL_NUMBER_OF (path), TRUE) ||
      !Healthy (t, TRUE) || !ExpectReg (t, 0xD23, 1, 1, 1) ||
      !PutReg (t, 0x400, 0xC0)) return FALSE;
  for (i = 0; i < 30; ++i) {
    if (!Healthy (t, FALSE) || !GetReg (t, 0x401, &status)) return FALSE;
    if ((status & 0xC0) == 0xC0) break;
    SleepMs (1);
  }
  TRACE_ID ("OUT4 muted status401=%04lx", status);
  return i < 30;
}

static BOOLEAN
QueueFrame (PUCHAR Iis, ULONG Frame, PULONG Underruns)
{
  ULONG n, con;
  for (n = 0; n < 1000; ++n) {
    con = Read32 (Iis, 0);
    if (!(con & TX_FULL)) {
      if (con & TX_STARVED) {
        Write32 (Iis, 0, IIS_IDLE | TX_STARVED | 1);
        ++*Underruns;
      }
      Write32 (Iis, TXD, Frame);
      return TRUE;
    }
    KeStallExecutionProcessor (2);
  }
  return FALSE;
}

static BOOLEAN
Stream (TONE *t)
{
  static const SHORT wave[48] = {
    0,135,268,397,518,631,733,822,897,957,1001,1027,
    1036,1027,1001,957,897,822,733,631,518,397,268,135,
    0,-135,-268,-397,-518,-631,-733,-822,-897,-957,-1001,-1027,
    -1036,-1027,-1001,-957,-897,-822,-733,-631,-518,-397,-268,-135
  };
  PUCHAR iis = t->Iis;
  ULONG n, underruns = 0, phase = 0, gain, packed;
  LONG sample;
  ULONGLONG start, now, last;
  BOOLEAN ok = FALSE;

  // Verify that the external clocks actually consume silence before unmuting.
  for (n = 0; n < 128 && !(Read32 (iis, 0) & TX_FULL); ++n) Write32 (iis, TXD, 0);
  TRACE_ID ("FIFO prefill=%lu FIC.level=%lu CON=%08lx", n,
            (Read32 (iis, 8) >> 8) & 15, Read32 (iis, 0));
  if (!n || n == 128) return FALSE;
  Write32 (iis, 0, IIS_IDLE | 1);
  if (!WaitBits (iis, 0, TX_FULL, 0)) return FALSE;
  start = KeQueryInterruptTime ();
  for (n = 0; n < 4800; ++n) {
    if (!(n % 240) && (!Healthy (t, FALSE) ||
        KeQueryInterruptTime () - start > 1400000ULL)) return FALSE;
    if (!QueueFrame (iis, 0, &underruns)) return FALSE;
  }
  now = KeQueryInterruptTime () - start;
  TRACE_ID ("silence 4800 ticks100ns=%lu underruns=%lu", (ULONG)now, underruns);
  if (now < 700000ULL || now > 1400000ULL) return FALSE;
  if (!Healthy (t, TRUE) || !ExpectReg (t, 0xD23, 1, 1, 1) ||
      !ExpectReg (t, 0x401, 0xC0, 0xC0, 1) || !Volume (t, FALSE)) return FALSE;

  // One SPI status read every 240 frames. No debug output in the hot path.
  underruns = 0;
  start = last = KeQueryInterruptTime ();
  for (n = 0; n < 96000; ++n) {
    if ((n % 240) == 0) {
      now = KeQueryInterruptTime ();
      if (now - start > 22000000ULL || now - last > 500000ULL ||
          !Healthy (t, FALSE)) goto Stop;
      last = now;
    }
    gain = n < 1024 ? n : (n >= 94976 ? 95999 - n : 1024);
    sample = ((LONG)wave[phase] * (LONG)gain) / 1024;
    packed = (USHORT)sample;
    if (!QueueFrame (iis, packed | (packed << 16), &underruns)) goto Stop;
    if (++phase == 48) phase = 0;
  }
  if (!WaitBits (iis, 0, TX_EMPTY, TX_EMPTY)) goto Stop;
  ok = Healthy (t, FALSE) && KeQueryInterruptTime () - start >= 18000000ULL;
Stop:
  t->Frames = n;
  t->Ticks = (ULONG)(KeQueryInterruptTime () - start);
  t->Underruns = underruns;
  t->EndCon = Read32 (iis, 0);
  t->EndFic = Read32 (iis, 8);
  return ok;
}

static BOOLEAN
Silence (TONE *t)
{
  BOOLEAN ok;
  // Always try both mutes and disable, even if a previous SPI transfer failed.
  ok = PutReg (t, 0x429, 0x35C);
  if (!PutReg (t, 0x42D, 0x35C)) ok = FALSE;
  if (!PutReg (t, 0x400, 0)) ok = FALSE;
  if (ok && (!ExpectReg (t, 0x400, 0xC0, 0, 1) ||
             !ExpectReg (t, 0x401, 0xC0, 0, 10))) ok = FALSE;
  if (!ok) {
    Field (t->Lb, BANK_DAT, CODEC_RESET_BIT, 0);
    TRACE_ID ("%s", "OUT4 off unconfirmed, asserted codec /RESET");
    return FALSE;
  }
  TRACE_ID ("%s", "mute sent, OUT4 off confirmed");
  if ((Read32 (t->Pmu, MAU_STAT) & 7) == 7) Write32 (t->Iis, 0, IIS_IDLE);
  if (!PutReg (t, 0x51A, 0) || !PutReg (t, 0x101, 0x204) || !PutReg (t, 0x171, 0)) return FALSE;
  return TRUE;
}

static VOID
ToneThread (PVOID Context)
{
  TONE *t = (TONE *)Context;
  BOOLEAN ok = FALSE;
  const char *stage = "MAU/AUDSS";
  if (AudioOn (t)) {
    stage = "codec boot";
    if (CodecBoot (t)) {
      stage = "AIF1/OUT4";
      if (Route (t)) {
        stage = "PCM";
        ok = Stream (t);
      }
    }
    if (!Silence (t)) ok = FALSE;
    TRACE_ID ("FIFO frames=%lu ticks100ns=%lu underruns=%lu CON=%08lx FIC=%lx thermal D21=%04lx",
              t->Frames, t->Ticks, t->Underruns, t->EndCon, t->EndFic, t->Thermal);
    // A2 restores the original GPIO state after this worker has exited.
    Field (t->Lb, BANK_DAT, CODEC_RESET_BIT, 0);
  }
  if (!AudioOff (t)) ok = FALSE;
  TRACE_ID ("A3 %s stage=%s", ok ? "stream complete" : "ABORT", stage);
  PsTerminateSystemThread (STATUS_SUCCESS);
}

static VOID
StartTone (PUCHAR Spi, PUCHAR Pins, PUCHAR Lb, PUCHAR Cmu)
{
  TONE t;
  HANDLE thread;
  OBJECT_ATTRIBUTES attr;
  NTSTATUS st;
  RtlZeroMemory (&t, sizeof (t));
  t.Spi = Spi;
  t.Pins = Pins;
  t.Lb = Lb;
  t.Cmu = Cmu;
  InitializeObjectAttributes (&attr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
  st = PsCreateSystemThread (&thread, SYNCHRONIZE, &attr, NULL, NULL, ToneThread, &t);
  if (!NT_SUCCESS (st)) {
    TRACE_ID ("A3 thread failed %08lx", (ULONG)st);
    return;
  }
  // Synchronous D0: the worker owns SPI and all mappings until termination.
  ZwWaitForSingleObject (thread, FALSE, NULL);
  ZwClose (thread);
}
