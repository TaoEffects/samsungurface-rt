/* hexsec.exe : lit (GENERIC_READ) les secteurs 0 et 1 de \\.\PhysicalDrive1 et
   affiche les 64 premiers octets de chacun + signature 55AA / "EFI PART". */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef void *HANDLE; typedef int BOOL;
typedef long long I64;
#define WINAPI __stdcall
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI SetFilePointerEx(HANDLE, I64, I64 *, DWORD);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *, unsigned long, DWORD, DWORD);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
static HANDLE out;
static void ps(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void hx(unsigned v, int d) { char b[9]; for (int i = 0; i < d; i++) { int x = (v >> (4 * (d - 1 - i))) & 15; b[i] = x < 10 ? '0' + x : 'a' + x - 10; } b[d] = 0; ps(b); }
void mainCRTStartup(void) {
  static const WCHAR name[] = { '\\','\\','.','\\','P','h','y','s','i','c','a','l','D','r','i','v','e','1',0 };
  unsigned char *buf; DWORD got; int s, i;
  out = GetStdHandle((DWORD)-11);
  HANDLE h = CreateFileW(name, 0x80000000u, 3, 0, 3, 0, 0);
  if (h == (HANDLE)-1) { ps("open err "); hx(GetLastError(), 8); ps("\r\n"); ExitProcess(1); }
  buf = (unsigned char *)VirtualAlloc(0, 4096, 0x3000, 4);
  for (s = 0; s < 2; s++) {
    got = 0;
    if (!SetFilePointerEx(h, (I64)s * 512, 0, 0) || !ReadFile(h, buf, 512, &got, 0) || got != 512) {
      ps("read err "); hx(GetLastError(), 8); ps("\r\n"); continue;
    }
    ps("LBA "); hx(s, 1); ps(":");
    for (i = 0; i < 64; i++) { ps(" "); hx(buf[i], 2); }
    ps("\r\n  sig510="); hx(buf[510], 2); hx(buf[511], 2);
    ps(buf[0]=='E'&&buf[1]=='F'&&buf[2]=='I'&&buf[3]==' ' ? " EFI-PART" : ""); ps("\r\n");
  }
  ExitProcess(0);
}
