// HAL extension for the ARM architectural VIRTUAL timer (CNTVCT/CNTV_CVAL/
// CNTV_CTL, PPI 27) on the Samsung Exynos 5420 SM-T700 (klimtwifi).
//
// Register blocks reproduced EXACTLY per the RE of hal.dll 9600 (kit
// sha 88ada948…), integrated Generic Timer driver 0x80020ad8-0x80020b94
// (calls HalpTimerRegister 0x8001ad78) — Claude, run v5B arbitration:
//
//   (1) COUNTER block (0x68 bytes):
//       [0]=1 TableVersion, [4]=0x68 TableSize, [8]=Initialize,
//       [0xC]=QueryCounter, [0x34]=0x18 InternalDataSize,
//       [0x38]=0x40 CounterBitWidth=64, [0x40]=CounterFrequency,
//       [0x48]=1 MaxDivisor, [0x4C]=0x8002 Capabilities (ALWAYS_ON|
//       COUNTER_READABLE, NOT per-processor), [0x60]=0xB KnownType,
//       [0x64]=0 Identifier, contexte[0]=1 (counter).
//
//   (2) INTERRUPT TIMER block (same 0x68 structure):
//       [0xC]=0 (no QueryCounter), [0x10]/[0x14]/[0x18] = ArmTimer/
//       AcknowledgeInterrupt/Stop (see ntsoc.h TIMER_FUNCTION_TABLE order),
//       [0x4C]=0x10231 (or 0x18231 with GTDT always-on flag),
//       [0x54]=GSIV 27, [0x58]=Polarity, [0x5C]=Mode,
//       [0x64]=1 Identifier, contexte[0]=2 (interrupts).
//
//   The second-role selector (0x8001c3b8) wants KnownType 0xB with
//   capability 0x200 — carried by 0x10231. The v5B run bugchecked 0x5C
//   (0x110, 0x05250631, 0x14, 0xC0000001) because NO type-0xB timer
//   registered (GTDT absent + CNTFRQ=0). PPI 27 is PROVEN usable by the
//   v5A-fix3 probe: CNTVCT 24.0 MHz, ISTATUS=1, GICC_IAR=27, no intrusion.
//
// CRITICAL (Claude): the HAL per-CPU init path compares CNTFRQ against the
// registered frequency and fails with 0xC00000A3 on mismatch. CNTFRQ is 0
// on this hardware, so this extension NEVER reads CNTFRQ anywhere: the
// frequency is the fixed 24 MHz crystal value (measured: CNTVCT delta
// +1 200 048 per 50 ms; MCT delta consistent at 24 MHz — doc 44/45).
//
// Model: halextgit (Wack0/NtHalExts) with the CNTFRQ reads removed and the
// 9600 capability values from the RE above (0x10000 is a 9600-era bit not
// present in Wack0's ntsoc.h — hence the raw value).

#include "halext.h"

#ifndef INIT_TRACE
#define INIT_TRACE 0
#endif

#if INIT_TRACE
// Breadcrumbs dans la fenetre fixe 0x9E07F000 (survit au reset chaud ; le
// firmware l'exporte avec le snapshot DRJ). Doc 40 : slot 1 = INIT = DLL
// chargee ; slot 3 = ARG = AddResourceGroup atteint ; 4/5 = resultats
// d'enregistrement. Avec le v5B, le verdict est AUSSI visible a l'ecran.
VOID HeiTrace(ULONG Slot, const char* Tag, unsigned long A, unsigned long B, unsigned long C);
#endif

#pragma pack(push)
#pragma pack(1)
typedef struct _EGIT_TABLE
{
	DESCRIPTION_HEADER Header;
	ULONGLONG MemoryMappedPhysicalAddress;
	ULONG SecurePhysicalTimerGsiv;
	ULONG NonSecurePhysicalTimerGsiv;
	ULONG VirtualTimerGsiv;
	ULONG HypervisorTimerEventGsiv;
	UCHAR SecurePhysicalTimerFlags;
	UCHAR NonSecurePhysicalTimerFlags;
	UCHAR VirtualTimerEventFlags;
	UCHAR HypervisorTimerEventFlags;
	ULONG GlobalFlags;
} EGIT_TABLE, *PEGIT_TABLE;

typedef struct _GTDT_TABLE
{
	DESCRIPTION_HEADER Header;
	ULONGLONG MemoryMappedPhysicalAddress;
	ULONG GlobalFlags;
	ULONG SecurePhysicalTimerGsiv;
	ULONG SecurePhysicalTimerFlags;
	ULONG NonSecurePhysicalTimerGsiv;
	ULONG NonSecurePhysicalTimerFlags;
	ULONG VirtualTimerEventGsiv;
	ULONG VirtualTimerEventFlags;
	ULONG NonSecurePhysicalTimer2Gsiv;
	ULONG NonSecurePhysicalTimer2Flags;
} GTDT_TABLE, *PGTDT_TABLE;
#pragma pack(pop)

typedef enum _VIRT_TIMER_TYPE {
	VirtTimerInvalid,
	VirtTimerCounter,     // contexte[0] = 1
	VirtTimerInterrupts   // contexte[0] = 2
} VIRT_TIMER_TYPE;

// rev4 (13/12/2026, Claude d'apres R1 Codex + G4 Gemini) : timer d'interruption
// declare TIMER_PER_PROCESSOR (0x1) SANS 0x10000. Le HAL appelle alors
// Initialize sur chaque AP (phase 0xF, hal RVA CBC4/CBDA-CBF6) mais partage le
// MEME contexte entre CPU (pas de duplication sans 0x10000, RVA 6F50). L'etat
// mutable (mode, echeance, periode) est donc range dans une case par coeur,
// indexee par MPIDR.Aff0. CNTV_CTL/CNTV_CVAL sont banques par coeur en materiel.
#define VIRT_MAX_CPUS 4
typedef struct _VIRT_CPU_STATE
{
	TIMER_MODE Mode;
	ULONG Pad;
	ULONGLONG LastCompareValue;
	ULONGLONG PeriodicInterval;
} VIRT_CPU_STATE;

typedef struct _VIRT_INTERNAL_DATA
{
	VIRT_TIMER_TYPE Type;
	ULONG Pad;
	VIRT_CPU_STATE Cpu[VIRT_MAX_CPUS];
} VIRT_INTERNAL_DATA, *PVIRT_INTERNAL_DATA;

// Fixed 24 MHz — the ONLY frequency source in this extension. Never CNTFRQ.
#define VIRT_TIMER_FREQUENCY_24MHZ 24000000ULL

// Fixed interrupt description, used when neither GTDT nor EGIT is present
// (our firmware publishes neither; values match the Gtdt.aslc intent and
// the v5A-fix3 PPI 27 probe: level-triggered, active-low).
#define VIRT_TIMER_GSIV           27
#define VIRT_TIMER_ACTIVE_HIGH    FALSE
#define VIRT_TIMER_EDGE_TRIGGERED FALSE

// 9600 capability values from the hal.dll RE (0x10000 is not in ntsoc.h).
#define VIRT_CAP_9600_EXTRA       0x00010000
#define VIRT_CAP_COUNTER_9600     0x00008002  // ALWAYS_ON | COUNTER_READABLE
// rev3 (Claude, 10/12/2026) : 0x10231 -> 0x230, comme halextmct (J0SH1X,
// Exynos 5420, Windows 8.1). Run rev2 : bugcheck 0x5C/0x8000/0xB pendant le
// 2e HextRegisterTimer (slot HEI 5 jamais ecrit). RE hal.dll 9600 :
// HalRegisterTimer (0x8001ad78) teste Capabilities & 0x10000 (0x8001ae12) ->
// stockage par processeur -> HalQueryMaximumProcessorCount (0x80021b08), qui
// bugcheck (0x80021c14, start.c l.0x23c, code 0xB) tant que le nombre de CPU
// n'est pas connu, ce qui est le cas a l'init des extensions. 0x10000 exige
// 0x1 (0x8001af52) ; 0x1 n'est accepte que pour KnownType 10/11/12. On retire
// les deux. Le selecteur du 2e role (0x8001c3b8 -> find(11, 0x200, 0, 0x50))
// reste satisfait : KnownType 0xB, 0x200, et 0x10 dans le masque 0x50.
// rev4 : 0x231 = 0x230 | TIMER_PER_PROCESSOR (0x1), toujours SANS 0x10000
// (R1 Codex : 0x1 accepte pour KnownType 11 sans 0x10000, AE00-AE08/AF52 ;
// 0x10000 seul declenche HalQueryMaximumProcessorCount, AE10-AE1C).
#define VIRT_CAP_INTERRUPT_9600 \
	(TIMER_PSEUDO_PERIODIC_CAPABLE | TIMER_ONE_SHOT_CAPABLE | \
	 TIMER_GENERATES_LINE_BASED_INTERRUPTS | 0x1) // 0x231 (rev3 : 0x230)

#define __mcr(coproc, opcode1, value, crn, crm, opcode2) \
	_MoveToCoprocessor(value, coproc, opcode1, crn, crm, opcode2)

#define __mrc _MoveFromCoprocessor

// Index du coeur courant : MPIDR.Aff0 (0..3 dans la grappe A15 de demarrage,
// cf. MpParkDxe : MPIDR = (MPIDR_BSP & 0xFF00) | coeur). Jamais de repli
// silencieux : un index hors plage reste borne mais ne peut depasser le tableau.
static ULONG VirtCpuIndex(void) {
	ULONG Mpidr = __mrc(15, 0, 0, 0, 5);
	return Mpidr & (VIRT_MAX_CPUS - 1);
}

static NTSTATUS VirtInitialize(PVIRT_INTERNAL_DATA TimerData) {
	// CNTKCTL = 2 (PL1VCTEN — userspace-visible virtual counter), exactly
	// like the integrated driver's per-CPU init (0x80022b2d sets CNTKCTL=2).
	__mcr(15, 0, 2u, 14, 1, 0);
	if (TimerData->Type == VirtTimerInterrupts) {
		// CNTV_CTL = 3 (ENABLED | MASKED) — mirrors the integrated driver's
		// per-CPU init (hal.dll 0x80022b2c, relecture Claude) : the timer
		// tracks its pending state while masked, until the HAL arms it
		// (ArmTimer sets CTL=1, Stop sets CTL=0).
		__mcr(15, 0, 3u, 14, 3, 1);
	}
	// CRITICAL DIFFERENCE vs halextgit: NO CNTFRQ READ, NO COMPARISON.
	// CNTFRQ is 0 on this hardware; the registered frequency is the fixed
	// 24 MHz crystal rate (see header). Returning failure here is what the
	// integrated driver would do (0xC00000A3 path at 0x80022b2c) — we never
	// fail on frequency.
	return STATUS_SUCCESS;
}

// The MSVC-only intrinsics _MoveFromCoprocessor64/_MoveToCoprocessor64 are
// not declared in this header set and clang does not provide them: use GNU
// inline asm (clang accepts it on thumbv7-pc-windows-msvc). Opc1 map per the
// ARMv7 arch + doc 44 v5A-fix3: CNTPCT=0, CNTVCT=1, CNTP_CVAL=2,
// CNTV_CVAL=3, CNTVOFF=4 (HYP only).

static ULONGLONG VirtReadCntvct(void) {
	ULONG Lo, Hi;
	// mrrc p15, opc1=1, RtLo, RtHi, c14  == CNTVCT
	__asm__ volatile ("mrrc p15, 1, %0, %1, c14" : "=r" (Lo), "=r" (Hi));
	return ((ULONGLONG)Hi << 32) | Lo;
}

static void VirtWriteCntvCval(ULONGLONG Value) {
	ULONG Lo = (ULONG)Value, Hi = (ULONG)(Value >> 32);
	// mcrr p15, opc1=3, RtLo, RtHi, c14  == CNTV_CVAL
	__asm__ volatile ("mcrr p15, 3, %0, %1, c14" : : "r" (Lo), "r" (Hi));
}

static ULONGLONG VirtQueryCounterImpl(void) {
	// CNTVCT (mrrc p15, opc1=1)
	return VirtReadCntvct();
}

ULONGLONG VirtQueryCounter(PVIRT_INTERNAL_DATA TimerData) {
	(void)TimerData;
	return VirtQueryCounterImpl();
}

void VirtSetTimerCompareValue(ULONGLONG Value) {
	// CNTV_CVAL (mcrr p15, opc1=3)
	VirtWriteCntvCval(Value);
}

NTSTATUS VirtArmTimer(PVIRT_INTERNAL_DATA TimerData, TIMER_MODE Mode, ULONGLONG TickCount) {
	VIRT_CPU_STATE *C = &TimerData->Cpu[VirtCpuIndex()];
	C->PeriodicInterval = TickCount;
	ULONGLONG CompareValue = VirtQueryCounterImpl() + TickCount;
	C->LastCompareValue = CompareValue;
	C->Mode = Mode;
	VirtSetTimerCompareValue(CompareValue);
	// CNTV_CTL = ENABLE
	__mcr(15, 0, 1, 14, 3, 1);
	return STATUS_SUCCESS;
}

void VirtAcknowledgeInterrupt(PVIRT_INTERNAL_DATA TimerData) {
	VIRT_CPU_STATE *C = &TimerData->Cpu[VirtCpuIndex()];
	if (C->Mode != TimerModePseudoPeriodic) return;

	ULONGLONG Counter = VirtQueryCounterImpl();
	ULONGLONG PeriodicInterval = C->PeriodicInterval;
	ULONGLONG LastCompareValue = C->LastCompareValue;
	ULONGLONG CompareValue = 0;
	if ( ((10 * PeriodicInterval) + LastCompareValue) >= Counter ) {
		CompareValue = LastCompareValue + PeriodicInterval;
	} else {
		CompareValue = PeriodicInterval + Counter;
	}
	C->LastCompareValue = CompareValue;
	VirtSetTimerCompareValue(CompareValue);
}

void VirtStop(PVIRT_INTERNAL_DATA TimerData) {
	// CNTV_CTL = 0
	__mcr(15, 0, 0, 14, 3, 1);
	TimerData->Cpu[VirtCpuIndex()].Mode = TimerModeInvalid;
}

void VirtSetInterruptVector(PVIRT_INTERNAL_DATA TimerData, ULONG Vector) {
	// No operation. This is only implemented to fix a bug in win8m3 and below.
	(void)TimerData;
	(void)Vector;
}

NTSTATUS
AddResourceGroup (
    __in ULONG Handle,
    __in PCSRT_RESOURCE_GROUP_HEADER ResourceGroup
    ) {
	TIMER_INITIALIZATION_BLOCK NewTimer = {0};
	VIRT_INTERNAL_DATA Data = {0};
	ULONG TimerEventGsiv = 0;
	BOOLEAN TimerIsActiveHigh = FALSE;
	KINTERRUPT_MODE TimerInterruptMode = LevelSensitive;

	// Interrupt description: try GTDT/EGIT if the firmware ever publishes
	// one; otherwise the fixed, probe-proven values. The firmware v5B
	// publishes NEITHER table (no GTDT by arbitration — see doc 45).
	PGTDT_TABLE Gtdt = HalSocGetAcpiTable('TDTG');
	if (Gtdt != NULL) {
		TimerEventGsiv = Gtdt->VirtualTimerEventGsiv;
		TimerIsActiveHigh = (Gtdt->VirtualTimerEventFlags & 2) != 0;
		if ((Gtdt->VirtualTimerEventFlags & 1) != 0) TimerInterruptMode = Latched;
	} else {
		PEGIT_TABLE Egit = HalSocGetAcpiTable('TIGE');
		if (Egit != NULL) {
			TimerEventGsiv = Egit->VirtualTimerGsiv;
			TimerIsActiveHigh = (Egit->VirtualTimerEventFlags & 2) == 0;
			if ((Egit->VirtualTimerEventFlags & 1) != 0) TimerInterruptMode = Latched;
		} else {
			TimerEventGsiv = VIRT_TIMER_GSIV;
			TimerIsActiveHigh = VIRT_TIMER_ACTIVE_HIGH;
			TimerInterruptMode = VIRT_TIMER_EDGE_TRIGGERED ? Latched : LevelSensitive;
		}
	}

	// ---------------- (1) COUNTER ----------------
	// [0]=1, [4]=0x68, [0x38]=0x40, [0x40]=24 MHz, [0x48]=1, [0x4C]=0x8002,
	// [0x60]=0xB, [0x64]=0, contexte[0]=1
	NewTimer.Header.TableVersion = 1;
	NewTimer.Header.TableSize = sizeof(NewTimer);  // 0x68 on this build
	NewTimer.Capabilities = VIRT_CAP_COUNTER_9600; // 0x8002 (try ALWAYS_ON first)
	NewTimer.CounterBitWidth = 64;
	NewTimer.CounterFrequency = VIRT_TIMER_FREQUENCY_24MHZ;
	NewTimer.FunctionTable.Initialize = (PTIMER_INITIALIZE)VirtInitialize;
	NewTimer.FunctionTable.QueryCounter = (PTIMER_QUERY_COUNTER)VirtQueryCounter;
	NewTimer.InternalData = &Data;
	NewTimer.InternalDataSize = sizeof(Data);      // rev4 : 8 + 4 x 24 = 0x68
	NewTimer.KnownType = 0xB;                      // same as the integrated driver
	NewTimer.MaxDivisor = 1;
	NewTimer.Identifier = 0;
	Data.Type = VirtTimerCounter;
	NTSTATUS Status;
#if INIT_TRACE
	HeiTrace(3, "ARG", ResourceGroup->VendorId,
	         ((ULONG)ResourceGroup->DeviceId << 16) | (ULONG)ResourceGroup->Revision, Handle);
#endif
	Status = HextRegisterTimer(Handle, ResourceGroup, &NewTimer);
#if INIT_TRACE
	HeiTrace(4, "CNT", (unsigned long)Status, VIRT_CAP_COUNTER_9600,
	         (unsigned long)(ULONG)NewTimer.CounterFrequency);
#endif
	if (!NT_SUCCESS(Status)) {
		// ALWAYS_ON refused: retry without it (halextgit pattern).
		NewTimer.Capabilities &= ~0x8000;
		NewTimer.KnownType = TimerUnknown;
		Data.Type = VirtTimerCounter;
		Status = HextRegisterTimer(Handle, ResourceGroup, &NewTimer);
#if INIT_TRACE
		HeiTrace(4, "CNTR", (unsigned long)Status,
		         (unsigned long)NewTimer.Capabilities, 0);
#endif
		if (!NT_SUCCESS(Status)) return Status;
	}

	// ---------------- (2) INTERRUPT TIMER (per-CPU) ----------------
	// [0xC]=0, [0x4C]=0x10231 (|0x8000 if the counter got ALWAYS_ON — the
	// integrated driver registers 0x18231 when the GTDT always-on flag is
	// present; we mirror what our counter achieved), [0x54]=GSIV,
	// [0x58]/[0x5C]=polarity/mode, [0x60]=0xB, [0x64]=1, contexte[0]=2
	NewTimer.Interrupt.Gsi = TimerEventGsiv;
	NewTimer.Interrupt.Polarity = TimerIsActiveHigh ? InterruptActiveHigh : InterruptActiveLow;
	NewTimer.Interrupt.Mode = TimerInterruptMode;
	NewTimer.Capabilities = VIRT_CAP_INTERRUPT_9600;  // 0x230 (rev3, voir define)
	// (0x18231 = 0x10231|0x8000 ne s'applique qu'avec le flag always-on de la
	//  GTDT, jamais publiee ici — voir RE Claude ; pas de miroir compteur.)
	NewTimer.FunctionTable.QueryCounter = NULL;
	NewTimer.FunctionTable.AcknowledgeInterrupt = (PTIMER_ACKNOWLEDGE_INTERRUPT)VirtAcknowledgeInterrupt;
	NewTimer.FunctionTable.ArmTimer = (PTIMER_CORE_TIMER)VirtArmTimer;
	NewTimer.FunctionTable.Stop = (PTIMER_STOP)VirtStop;
	NewTimer.FunctionTable.SetInterruptVector = (PTIMER_SET_INTERRUPT_VECTOR)VirtSetInterruptVector;
	NewTimer.KnownType = 0xB;
	NewTimer.Identifier = 1;
	Data.Type = VirtTimerInterrupts;
	Status = HextRegisterTimer(Handle, ResourceGroup, &NewTimer);
#if INIT_TRACE
	HeiTrace(5, "TIM", (unsigned long)Status,
	         (unsigned long)NewTimer.Capabilities, TimerEventGsiv);
#endif
	return Status;
}
