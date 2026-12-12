/* usblogw.exe FICHIER : envoie FICHIER vers \\.\UsbLog (exynosdwc3 -> USB -> PS5). */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef void *HANDLE; typedef int BOOL;
#define WINAPI __stdcall
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) WCHAR *WINAPI GetCommandLineW(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
static HANDLE out;
static void ps(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void dc(DWORD v) { char b[12]; int i = 11; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); ps(b + i); }
static char buf[4096];
void mainCRTStartup(void) {
  out = GetStdHandle((DWORD)-11);
  WCHAR *c = GetCommandLineW();
  if (*c == '"') { c++; while (*c && *c != '"') c++; if (*c) c++; } else { while (*c && *c != ' ') c++; }
  while (*c == ' ') c++;
  static const WCHAR dev[] = { '\\','\\','.','\\','U','s','b','L','o','g',0 };
  HANDLE h = CreateFileW(dev, 0x40000000u, 3, 0, 3, 0, 0);
  if (h == (HANDLE)-1) { ps("usblogw: ECHEC ouverture \\\\.\\UsbLog, erreur "); dc(GetLastError()); ps("\r\n"); ExitProcess(1); }
  HANDLE f = CreateFileW(c, 0x80000000u, 3, 0, 3, 0, 0);
  if (f == (HANDLE)-1) { ps("usblogw: ECHEC ouverture fichier, erreur "); dc(GetLastError()); ps("\r\n"); ExitProcess(2); }
  DWORD tot = 0, n, w;
  while (ReadFile(f, buf, sizeof buf, &n, 0) && n) {
    if (!WriteFile(h, buf, n, &w, 0)) { ps("usblogw: ECHEC ecriture, erreur "); dc(GetLastError()); ps("\r\n"); ExitProcess(3); }
    tot += n;
  }
  ps("usblogw: "); dc(tot); ps(" octets envoyes vers USB\r\n");
  CloseHandle(f); CloseHandle(h); ExitProcess(0);
}
