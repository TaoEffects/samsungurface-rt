/* cpuspeed.exe (samsungurface, Claude 13/12/2026) — Windows RT 8.1 ARM32, sans CRT.
   Mesures en lecture seule :
   1. frequence effective du coeur : boucle de N additions dependantes (1 cycle
      chacune sur Cortex-A15) chronometree par QueryPerformanceCounter ;
   2. nombre de processeurs vus par Windows ;
   3. debit brut de lecture de la carte : 64 Mio lus sur \\.\PhysicalDrive0 sans cache,
      par blocs de 1 Mio (lecture seule, demande les droits SYSTEM/administrateur). */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef void *HANDLE; typedef int BOOL;
typedef long long LL; typedef unsigned long long U64;
#define WINAPI __stdcall
typedef struct { unsigned short a, b; DWORD PageSize; void *MinA, *MaxA; DWORD ActiveMask, NumberOfProcessors, Type, Gran; unsigned short Level, Rev; } SYSINFO;
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
__declspec(dllimport) BOOL WINAPI QueryPerformanceCounter(LL *);
__declspec(dllimport) BOOL WINAPI QueryPerformanceFrequency(LL *);
__declspec(dllimport) void WINAPI GetSystemInfo(SYSINFO *);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *, DWORD, DWORD, DWORD);
__declspec(dllimport) BOOL WINAPI SetThreadPriority(HANDLE, int);
__declspec(dllimport) HANDLE WINAPI GetCurrentThread(void);

static HANDLE out;
static void ps(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void pu(U64 v) { char b[24]; int i = 23; b[i] = 0; do { U64 q = 0, r = v; /* v / 10 sans __rt_udiv64 */
    U64 bit = 1ULL << 63; r = 0; for (int k = 63; k >= 0; k--) { r = (r << 1) | ((v >> k) & 1); if (r >= 10) { r -= 10; q |= 1ULL << k; } } (void)bit;
    b[--i] = (char)('0' + r); v = q; } while (v); ps(b + i); }
static U64 udiv(U64 n, U64 d) { U64 q = 0, r = 0; for (int k = 63; k >= 0; k--) { r = (r << 1) | ((n >> k) & 1); if (r >= d) { r -= d; q |= 1ULL << k; } } return q; }

static void spin(DWORD n)
{
  /* 16 additions dependantes par tour + boucle (subs/bne) */
  __asm__ volatile (
    "1:\n"
    "add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n"
    "add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n"
    "add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n"
    "add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n add r1, r1, #1\n"
    "subs %0, %0, #1\n bne 1b\n" : "+r"(n) : : "r1", "cc");
}

int main(void)
{
  LL f, t0, t1; SYSINFO si; U64 best = 0;
  out = GetStdHandle((DWORD)-11);
  ps("=== cpuspeed ===\r\n");
  GetSystemInfo(&si);
  ps("processeurs : "); pu(si.NumberOfProcessors); ps(", masque actif 0x"); { char h[9]; for (int i = 0; i < 8; i++) { DWORD d = (si.ActiveMask >> (28 - 4 * i)) & 15; h[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10); } h[8] = 0; ps(h); } ps("\r\n");
  QueryPerformanceFrequency(&f);
  ps("QPC : "); pu((U64)f); ps(" Hz\r\n");
  SetThreadPriority(GetCurrentThread(), 15);
  for (int r = 0; r < 5; r++) {
    DWORD n = 2000000;                /* 2e6 tours x 16 = 32e6 additions */
    QueryPerformanceCounter(&t0); spin(n); QueryPerformanceCounter(&t1);
    U64 dt = (U64)(t1 - t0); if (!dt) dt = 1;
    U64 mhz = udiv((U64)n * 16 * (U64)f, dt * 1000000ULL);
    ps("essai "); pu(r + 1); ps(" : ~"); pu(mhz); ps(" MHz (1 add/cycle)\r\n");
    if (mhz > best) best = mhz;
  }
  SetThreadPriority(GetCurrentThread(), 0);
  ps("FREQUENCE EFFECTIVE MAX ~"); pu(best); ps(" MHz\r\n");

  /* debit de lecture brut */
  static const WCHAR dev[] = { '\\','\\','.','\\','P','h','y','s','i','c','a','l','D','r','i','v','e','0',0 };
  HANDLE h = CreateFileW(dev, 0x80000000 /* GENERIC_READ */, 3, 0, 3 /* OPEN_EXISTING */, 0x20000000 /* NO_BUFFERING */, 0);
  if (h == (HANDLE)-1) { ps("PhysicalDrive0 : ouverture refusee, erreur "); pu(GetLastError()); ps("\r\n"); ExitProcess(0); }
  void *buf = VirtualAlloc(0, 1 << 20, 0x3000, 4);
  DWORD got, total = 0;
  QueryPerformanceCounter(&t0);
  for (int i = 0; i < 64; i++) { if (!ReadFile(h, buf, 1 << 20, &got, 0) || got == 0) { ps("lecture : erreur "); pu(GetLastError()); ps("\r\n"); break; } total += got; }
  QueryPerformanceCounter(&t1);
  CloseHandle(h);
  { U64 dt = (U64)(t1 - t0); if (!dt) dt = 1;
    U64 kbs = udiv((U64)total * (U64)f, dt * 1024ULL);
    ps("LECTURE CARTE : "); pu(total >> 20); ps(" Mio en "); pu(udiv(dt * 1000ULL, (U64)f)); ps(" ms = "); pu(kbs); ps(" Kio/s\r\n"); }
  ExitProcess(0);
  return 0;
}
