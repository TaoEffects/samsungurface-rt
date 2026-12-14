/* agent.exe (samsungurface, Claude 13/12/2026) — Windows RT 8.1 ARM32, sans CRT.
   Canal de commandes PS5 -> tablette : interroge \\.\UsbLog (pilote exynosdwc3,
   commande USBDBG_CMDPUT), execute « cmd.exe /c <commande> » avec un delai maximal
   de 120 s, puis renvoie la sortie dans le log USB entre deux marqueurs :
     @@BEGIN <n>   ...sortie...   @@END <n> rc=<code>
   Lance au demarrage en SYSTEM par une tache planifiee (kit WinRE). */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef void *HANDLE; typedef int BOOL;
#define WINAPI __stdcall
typedef struct { DWORD cb; WCHAR *r, *desk, *title; DWORD x, y, xs, ys, xc, yc, fill, flags;
                 unsigned short show, r2; void *r3; HANDLE in, out, err; } STARTUPINFOW;
typedef struct { HANDLE hProcess, hThread; DWORD pid, tid; } PROCESS_INFORMATION;
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) BOOL WINAPI CreateProcessW(const WCHAR *, WCHAR *, void *, void *, BOOL, DWORD, void *,
                                                 const WCHAR *, STARTUPINFOW *, PROCESS_INFORMATION *);
__declspec(dllimport) DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) BOOL WINAPI TerminateProcess(HANDLE, unsigned);
__declspec(dllimport) BOOL WINAPI GetExitCodeProcess(HANDLE, DWORD *);
__declspec(dllimport) void WINAPI Sleep(DWORD);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
__declspec(dllimport) BOOL WINAPI DeleteFileW(const WCHAR *);
__declspec(dllimport) DWORD WINAPI SetFilePointer(HANDLE, long, long *, DWORD);

#define INVALID ((HANDLE)-1)
static HANDLE gLog = INVALID;
static const WCHAR kLog[] = L"\\\\.\\UsbLog";
static const WCHAR kOut[] = L"C:\\diag\\agent-out.txt";
static char gBuf[1100];
static WCHAR gCmd[1400];
static char gOut[4096];

static DWORD slen(const char *s) { DWORD n = 0; while (s[n]) n++; return n; }
static void put(const char *s, DWORD n) { DWORD w; if (gLog != INVALID) WriteFile(gLog, s, n, &w, 0); }
static void puts_(const char *s) { put(s, slen(s)); }
static void putu(DWORD v) { char b[12]; int i = 11; b[i] = 0; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); puts_(b + i); }

static void run(DWORD seq, const char *cmd, DWORD len)
{
  static const WCHAR pre[] = L"cmd.exe /c (";
  static const WCHAR post[] = L") > C:\\diag\\agent-out.txt 2>&1";
  STARTUPINFOW si; PROCESS_INFORMATION pi; DWORD i, n = 0, rc = 0xFFFFFFFF, got; HANDLE f;
  char *p = (char *)&si; for (i = 0; i < sizeof si; i++) p[i] = 0; si.cb = sizeof si;
  for (i = 0; pre[i]; i++) gCmd[n++] = pre[i];
  for (i = 0; i < len && n < 1300; i++) gCmd[n++] = (WCHAR)(unsigned char)cmd[i];
  for (i = 0; post[i]; i++) gCmd[n++] = post[i];
  gCmd[n] = 0;
  DeleteFileW(kOut);
  puts_("@@BEGIN "); putu(seq); puts_("\n");
  if (!CreateProcessW(0, gCmd, 0, 0, 0, 0x08000000 /* CREATE_NO_WINDOW */, 0, L"C:\\", &si, &pi)) {
    puts_("agent : CreateProcess echoue\n");
  } else {
    if (WaitForSingleObject(pi.hProcess, 120000) != 0) {
      TerminateProcess(pi.hProcess, 1); puts_("agent : DELAI DEPASSE (120 s), processus tue\n");
    }
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    f = CreateFileW(kOut, 0x80000000, 3, 0, 3, 0, 0);
    if (f != INVALID) {
      while (ReadFile(f, gOut, sizeof gOut, &got, 0) && got) put(gOut, got);
      CloseHandle(f);
    }
  }
  puts_("\n@@END "); putu(seq); puts_(" rc="); putu(rc); puts_("\n");
}

/* Fichiers sans retirer la carte :
     @new <chemin>          cree ou vide le fichier
     @put <chemin> <hex>    ajoute les octets (hexadecimal) en fin de fichier
   La reponse donne la taille ecrite. */
static WCHAR gPath[300];
static int hexv(char c) { return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1; }
static void filecmd(DWORD seq, char *c, DWORD len)
{
  DWORD i = 5, n = 0, w = 0, k; HANDLE f; int create = (c[1] == 'n');
  while (i < len && c[i] != ' ' && n < 299) gPath[n++] = (WCHAR)(unsigned char)c[i++];
  gPath[n] = 0;
  puts_("@@BEGIN "); putu(seq); puts_("\n");
  f = CreateFileW(gPath, 0x40000000, 0, 0, create ? 2 : 4 /* CREATE_ALWAYS : OPEN_ALWAYS */, 0x80, 0);
  if (f == INVALID) { puts_("agent : ouverture du fichier impossible\n"); }
  else {
    SetFilePointer(f, 0, 0, 2 /* FILE_END */);
    if (!create) {
      for (i++, k = 0; i + 1 < len; i += 2) {
        int a = hexv(c[i]), b = hexv(c[i + 1]);
        if (a < 0 || b < 0) break;
        gOut[k++] = (char)(a * 16 + b);
      }
      WriteFile(f, gOut, k, &w, 0);
    }
    CloseHandle(f);
    puts_("ok "); putu(w); puts_(" octets\n");
  }
  puts_("\n@@END "); putu(seq); puts_(" rc=0\n");
}

int main(void)
{
  DWORD got;
  for (;;) {
    if (gLog == INVALID) {
      gLog = CreateFileW(kLog, 0xC0000000 /* RW */, 3, 0, 3, 0, 0);
      if (gLog == INVALID) { Sleep(5000); continue; }
      puts_("agent : pret (canal de commandes)\n");
    }
    if (!ReadFile(gLog, gBuf, sizeof gBuf - 1, &got, 0)) { CloseHandle(gLog); gLog = INVALID; continue; }
    if (got > 9 && gBuf[4] == '@' && (gBuf[5] == 'p' || gBuf[5] == 'n')) { gBuf[got] = 0; filecmd(*(DWORD *)gBuf, gBuf + 4, got - 4); }
    else if (got > 4) run(*(DWORD *)gBuf, gBuf + 4, got - 4);
    else Sleep(500);
  }
  return 0;
}
