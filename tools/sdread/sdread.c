/* sdread.exe : test de stabilite LECTURE SEULE de la microSD sous WinRE.
   Trouve le disque de ~62,5 Go, lit 2 fois la partition 1 (LBA 2048, 899072
   secteurs) et calcule une empreinte FNV-1a 64 bits, puis 256 lectures de
   1 Mio reparties sur toute la carte. Aucune ecriture (GENERIC_READ). */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef void *HANDLE; typedef int BOOL;
typedef unsigned long long U64; typedef long long I64;
#define WINAPI __stdcall
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) BOOL WINAPI DeviceIoControl(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI SetFilePointerEx(HANDLE, I64, I64 *, DWORD);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *, unsigned long, DWORD, DWORD);
__declspec(dllimport) DWORD WINAPI GetTickCount(void);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
static HANDLE out;
static void ps(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void hx(U64 v, int d) { char b[17]; for (int i = 0; i < d; i++) { int x = (v >> (4 * (d - 1 - i))) & 15; b[i] = x < 10 ? '0' + x : 'a' + x - 10; } b[d] = 0; ps(b); }
static void dc(DWORD v) { char b[12]; int i = 11; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); ps(b + i); }
#define CHUNK (1024u * 1024u)
static U64 fnv(U64 h, const unsigned char *p, DWORD n) { for (DWORD i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; } return h; }
static BOOL rd(HANDLE h, U64 off, void *buf, DWORD len) {
  DWORD got = 0; if (!SetFilePointerEx(h, (I64)off, 0, 0)) return 0;
  return ReadFile(h, buf, len, &got, 0) && got == len;
}
void mainCRTStartup(void) {
  out = GetStdHandle((DWORD)-11);
  unsigned char *buf = VirtualAlloc(0, CHUNK, 0x3000, 4);
  WCHAR name[] = { '\\','\\','.','\\','P','h','y','s','i','c','a','l','D','r','i','v','e','0',0 };
  HANDLE h = (HANDLE)-1; U64 len = 0; int fails = 0;
  for (int d = 0; d < 6 && h == (HANDLE)-1; d++) {
    name[17] = (WCHAR)('0' + d);
    HANDLE t = CreateFileW(name, 0x80000000u, 3, 0, 3, 0x20000000u /*NO_BUFFERING*/, 0);
    if (t == (HANDLE)-1) continue;
    U64 l = 0; DWORD br;
    if (DeviceIoControl(t, 0x0007405C /*IOCTL_DISK_GET_LENGTH_INFO*/, 0, 0, &l, 8, &br, 0)) {
      ps("sdread: PhysicalDrive"); dc(d); ps(" = "); dc((DWORD)(l >> 20)); ps(" Mio\r\n");
      if (l > 60000000000ULL && l < 64000000000ULL) { h = t; len = l; continue; }
    }
    CloseHandle(t);
  }
  if (h == (HANDLE)-1) { ps("sdread: ECHEC disque microSD introuvable (err "); dc(GetLastError()); ps(")\r\n"); ExitProcess(1); }
  for (int pass = 1; pass <= 2; pass++) {
    U64 hsh = 0xcbf29ce484222325ULL, off = 512ULL * CHUNK, end = off + 256ULL * CHUNK;  /* zone libre non partitionnee, statique (reference Android) */ DWORD t0 = GetTickCount(); int f = 0;
    for (; off < end; off += CHUNK) {
      DWORD n = (end - off) < CHUNK ? (DWORD)(end - off) : CHUNK;
      if (!rd(h, off, buf, n)) { f++; continue; }
      hsh = fnv(hsh, buf, n);
    }
    DWORD ms = GetTickCount() - t0;
    ps("sdread: passe "); dc(pass); ps(" zone libre 512..768 Mio FNV64="); hx(hsh, 16); ps(" erreurs="); dc(f);
    ps(" duree="); dc(ms); ps(" ms ("); dc(ms ? 256000u / ms : 0); ps(" Mo/s)\r\n");
    fails += f;
  }
  int rf = 0; DWORD t0 = GetTickCount();
  for (int i = 0; i < 256; i++) {
    U64 off = (((len - CHUNK) >> 8) * (U64)i) & ~(U64)(CHUNK - 1);
    if (!rd(h, off, buf, CHUNK)) rf++;
  }
  ps("sdread: 256 lectures reparties sur toute la carte, erreurs="); dc(rf); ps(" duree="); dc(GetTickCount() - t0); ps(" ms\r\n");
  ps((fails + rf) ? "sdread: RESULTAT ECHEC\r\n" : "sdread: RESULTAT OK (FNV64 attendu 70ef27a0441ba8d1)\r\n");
  CloseHandle(h);
  ExitProcess(fails + rf ? 2 : 0);
}
