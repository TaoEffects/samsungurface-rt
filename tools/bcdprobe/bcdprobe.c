/* bcdprobe.exe (samsungurface, Claude 12/12/2026) — Windows RT 8.1 ARM32, sans CRT.
   Lecture seule, sauf chargements/déchargements de ruches de test (HKLM\BCDPROBE*).
   But : comparer la partition système vue par le noyau, le volume S:, les variables
   UEFI, et le chargement du BCD en ruche machine depuis plusieurs emplacements.
   Usage : bcdprobe.exe   (S: = ESP, copies attendues en X:\diag\BCD.x et C:\bcdtest\BCD) */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef unsigned short USHORT;
typedef void *HANDLE; typedef int BOOL; typedef long LONG; typedef unsigned long long U64;
typedef void *HKEY; typedef unsigned char BYTE;
#define WINAPI __stdcall
#define NTAPI __stdcall
typedef struct { DWORD LowPart; LONG HighPart; } LUID;
typedef struct { LUID Luid; DWORD Attributes; } LUID_AND_ATTRIBUTES;
typedef struct { DWORD PrivilegeCount; LUID_AND_ATTRIBUTES Privileges[1]; } TOKEN_PRIVILEGES;
typedef struct { USHORT Length; USHORT MaximumLength; WCHAR *Buffer; } UNICODE_STRING;

__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
__declspec(dllimport) BOOL WINAPI DeviceIoControl(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *);
__declspec(dllimport) DWORD WINAPI QueryDosDeviceW(const WCHAR *, WCHAR *, DWORD);
__declspec(dllimport) unsigned WINAPI GetDriveTypeW(const WCHAR *);
__declspec(dllimport) DWORD WINAPI GetFileAttributesW(const WCHAR *);
__declspec(dllimport) DWORD WINAPI GetFirmwareEnvironmentVariableW(const WCHAR *, const WCHAR *, void *, DWORD);
__declspec(dllimport) HANDLE WINAPI GetCurrentProcess(void);
__declspec(dllimport) BOOL WINAPI OpenProcessToken(HANDLE, DWORD, HANDLE *);
__declspec(dllimport) BOOL WINAPI LookupPrivilegeValueW(const WCHAR *, const WCHAR *, LUID *);
__declspec(dllimport) BOOL WINAPI AdjustTokenPrivileges(HANDLE, BOOL, TOKEN_PRIVILEGES *, DWORD, void *, DWORD *);
__declspec(dllimport) LONG WINAPI RegLoadKeyW(HKEY, const WCHAR *, const WCHAR *);
__declspec(dllimport) LONG WINAPI RegUnLoadKeyW(HKEY, const WCHAR *);
__declspec(dllimport) LONG WINAPI RegOpenKeyExW(HKEY, const WCHAR *, DWORD, DWORD, HKEY *);
__declspec(dllimport) LONG WINAPI RegCloseKey(HKEY);
__declspec(dllimport) LONG NTAPI NtQuerySystemInformation(DWORD, void *, DWORD, DWORD *);

#define HKLM ((HKEY)(unsigned long)0x80000002)
static HANDLE out;
static void ps(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void pw(const WCHAR *s) { char b[2]; b[1] = 0; while (*s) { b[0] = (*s < 128 && *s >= 32) ? (char)*s : '?'; ps(b); s++; } }
static void pwn(const WCHAR *s, unsigned n) { char b[2]; b[1] = 0; while (n-- && *s) { b[0] = (*s < 128 && *s >= 32) ? (char)*s : '?'; ps(b); s++; } }
static void hx(U64 v, int d) { char b[17]; int i; for (i = d - 1; i >= 0; i--) { b[i] = "0123456789abcdef"[v & 15]; v >>= 4; } b[d] = 0; ps(b); }
static U64 div10(U64 v, unsigned *rem) {   /* sans __rt_udiv64 : division binaire */
  U64 q = 0; unsigned r = 0; int i;
  for (i = 63; i >= 0; i--) { r = (r << 1) | (unsigned)((v >> i) & 1); q <<= 1; if (r >= 10) { r -= 10; q |= 1; } }
  *rem = r; return q;
}
static void dc(U64 v) { char b[24]; int i = 23; unsigned r; b[i] = 0; do { v = div10(v, &r); b[--i] = (char)('0' + r); } while (v); ps(b + i); }
static void nl(void) { ps("\r\n"); }
static void wcat(WCHAR *d, const WCHAR *s) { while (*d) d++; while (*s) *d++ = *s++; *d = 0; }
static void wcpy(WCHAR *d, const WCHAR *s) { *d = 0; wcat(d, s); }
static void dump(const BYTE *p, DWORD n) { DWORD i; for (i = 0; i < n; i++) { hx(p[i], 2); ps((i % 16 == 15) ? "\r\n      " : " "); } nl(); }

static void priv(const WCHAR *name) {
  HANDLE t; TOKEN_PRIVILEGES tp;
  if (!OpenProcessToken(GetCurrentProcess(), 0x28, &t)) { ps("  OpenProcessToken err "); dc(GetLastError()); nl(); return; }
  tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = 2;
  if (!LookupPrivilegeValueW(0, name, &tp.Privileges[0].Luid)) { ps("  Lookup err "); dc(GetLastError()); nl(); CloseHandle(t); return; }
  AdjustTokenPrivileges(t, 0, &tp, sizeof tp, 0, 0);
  ps("  privilege "); pw(name); ps(" -> "); dc(GetLastError()); nl();
  CloseHandle(t);
}

static __declspec(align(8)) BYTE buf[8192];
static WCHAR syspart[512];   /* \Device\HarddiskVolumeN */

static void devinfo(const WCHAR *path) {
  DWORD r; HANDLE h;
  ps("  ["); pw(path); ps("]\r\n");
  h = CreateFileW(path, 0, 3, 0, 3, 0, 0);
  if (h == (HANDLE)-1) { ps("    ouverture ECHEC err "); dc(GetLastError()); nl(); return; }
  if (DeviceIoControl(h, 0x2D1080, 0, 0, buf, 12, &r, 0)) {          /* IOCTL_STORAGE_GET_DEVICE_NUMBER */
    DWORD *v = (DWORD *)buf; ps("    devnum type="); hx(v[0], 4); ps(" disk="); dc(v[1]); ps(" part="); dc(v[2]); nl();
  } else { ps("    GET_DEVICE_NUMBER err "); dc(GetLastError()); nl(); }
  {
    DWORD q[3] = { 0, 0, 0 };                                         /* StorageDeviceProperty, PropertyStandardQuery */
    if (DeviceIoControl(h, 0x2D1400, q, 12, buf, sizeof buf, &r, 0) && r >= 32) {
      ps("    StorageDeviceProperty removable="); dc(buf[10]); ps(" devtype="); hx(buf[8], 2);
      ps(" bustype="); dc(*(DWORD *)(buf + 28)); nl();
    } else { ps("    QUERY_PROPERTY err "); dc(GetLastError()); nl(); }
  }
  if (DeviceIoControl(h, 0x70048, 0, 0, buf, sizeof buf, &r, 0)) {     /* IOCTL_DISK_GET_PARTITION_INFO_EX */
    DWORD style = *(DWORD *)buf;
    ps("    partition style="); dc(style); ps(" start="); dc(*(U64 *)(buf + 8)); ps(" len="); dc(*(U64 *)(buf + 16));
    ps(" num="); dc(*(DWORD *)(buf + 24)); nl();
    if (style == 1) { ps("    gpt type="); dump(buf + 32, 16); ps("    gpt id  ="); dump(buf + 48, 16); ps("    gpt attr="); hx(*(U64 *)(buf + 64), 16); nl(); }
    else if (style == 0) { ps("    mbr type="); hx(buf[32], 2); ps(" boot="); dc(buf[33]); nl(); }
  } else { ps("    PARTITION_INFO_EX err "); dc(GetLastError()); nl(); }
  CloseHandle(h);
}

static void fattr(const WCHAR *p) {
  DWORD a = GetFileAttributesW(p);
  ps("  "); pw(p); ps(" : ");
  if (a == 0xFFFFFFFFu) { ps("ERR "); dc(GetLastError()); } else { ps("attr="); hx(a, 8); }
  nl();
}

static void tryopen(const WCHAR *p, DWORD access, DWORD share, const char *label) {
  HANDLE h = CreateFileW(p, access, share, 0, 3, 0, 0);
  ps("  open "); ps(label); ps(" "); pw(p); ps(" : ");
  if (h == (HANDLE)-1) { ps("ERR "); dc(GetLastError()); } else { ps("OK"); CloseHandle(h); }
  nl();
}

static void tryload(const WCHAR *key, const WCHAR *file) {
  LONG e; HKEY k; WCHAR sub[64];
  ps("  RegLoadKey HKLM\\"); pw(key); ps(" <- "); pw(file); ps(" : ");
  e = RegLoadKeyW(HKLM, key, file);
  if (e) { ps("ERR "); dc((DWORD)e); nl(); return; }
  wcpy(sub, key); wcat(sub, L"\\Objects");
  if (RegOpenKeyExW(HKLM, sub, 0, 0x20019, &k)) ps("OK, Objects absent");
  else { ps("OK, Objects present"); RegCloseKey(k); }
  ps(", unload "); dc((DWORD)RegUnLoadKeyW(HKLM, key)); nl();
}

static void fwvar(const WCHAR *name) {
  DWORD n = GetFirmwareEnvironmentVariableW(name, L"{8BE4DF61-93CA-11D2-AA0D-00E098032B8C}", buf, sizeof buf);
  ps("  "); pw(name); ps(" : ");
  if (!n) { ps("ERR "); dc(GetLastError()); nl(); return; }
  dc(n); ps(" octets\r\n      "); dump(buf, n > 96 ? 96 : n);
  if (name[0] == 'B' && name[4] != 'C' && name[4] != 'O' && n > 6) {    /* Boot#### : Attributes(4) PathLen(2) Description */
    ps("      desc=\""); pwn((const WCHAR *)(buf + 6), 64); ps("\"\r\n");
  }
}

void mainCRTStartup(void) {
  DWORD r; LONG st; static WCHAR t[1024];
  out = GetStdHandle((DWORD)-11);
  ps("=== bcdprobe v1 ===\r\n");
  priv(L"SeSystemEnvironmentPrivilege"); priv(L"SeRestorePrivilege"); priv(L"SeBackupPrivilege");

  ps("--- [P1] SystemSystemPartitionInformation (98) ---\r\n");
  st = NtQuerySystemInformation(98, buf, sizeof buf, &r);
  ps("  status="); hx((DWORD)st, 8); nl();
  if (st >= 0) {
    UNICODE_STRING *u = (UNICODE_STRING *)buf;
    unsigned i, n = u->Length / 2; for (i = 0; i < n && i < 500; i++) syspart[i] = u->Buffer[i]; syspart[i] = 0;
    ps("  syspart="); pw(syspart); nl();
  }
  ps("--- [P2] SystemBootEnvironmentInformation (90) ---\r\n");
  st = NtQuerySystemInformation(90, buf, sizeof buf, &r);
  ps("  status="); hx((DWORD)st, 8); ps(" len="); dc(r); nl();
  if (st >= 0) { ps("  BootIdentifier="); dump(buf, 16); ps("  FirmwareType="); dc(*(DWORD *)(buf + 16)); ps(" BootFlags="); hx(*(U64 *)(buf + 24), 16); nl(); }

  ps("--- [P3] QueryDosDevice ---\r\n");
  { const WCHAR *d[] = { L"S:", L"C:", L"X:" }; unsigned i;
    for (i = 0; i < 3; i++) { ps("  "); pw(d[i]); ps(" -> "); if (QueryDosDeviceW(d[i], t, 1024)) pw(t); else { ps("ERR "); dc(GetLastError()); } nl(); } }
  ps("  GetDriveType(S:\\)="); dc(GetDriveTypeW(L"S:\\")); ps(" (2=amovible 3=fixe)\r\n");

  ps("--- [P4] Identite des peripheriques ---\r\n");
  devinfo(L"\\\\.\\S:");
  devinfo(L"\\\\.\\C:");
  devinfo(L"\\\\.\\PhysicalDrive0");
  if (syspart[0]) { wcpy(t, L"\\\\?\\GLOBALROOT"); wcat(t, syspart); devinfo(t); }

  ps("--- [P5] Fichiers BCD (attributs, ouverture) ---\r\n");
  fattr(L"S:\\EFI\\Microsoft\\Boot\\BCD"); fattr(L"S:\\EFI\\Microsoft\\Boot\\BCD.LOG");
  fattr(L"S:\\EFI\\Microsoft\\Boot\\BCD.LOG1"); fattr(L"S:\\EFI\\Microsoft\\Boot\\BCD.LOG2");
  tryopen(L"S:\\EFI\\Microsoft\\Boot\\BCD", 0x80000000u, 3, "R/partage");
  tryopen(L"S:\\EFI\\Microsoft\\Boot\\BCD", 0xC0000000u, 0, "RW/exclusif");
  if (syspart[0]) {
    wcpy(t, L"\\\\?\\GLOBALROOT"); wcat(t, syspart); wcat(t, L"\\EFI\\Microsoft\\Boot\\BCD");
    fattr(t); tryopen(t, 0x80000000u, 3, "R/partage"); tryopen(t, 0xC0000000u, 0, "RW/exclusif");
  }

  ps("--- [P6] Variables UEFI (GUID global) ---\r\n");
  fwvar(L"BootCurrent"); fwvar(L"BootOrder"); fwvar(L"BootNext"); fwvar(L"Timeout");
  { WCHAR v[9] = L"Boot0000"; unsigned i; for (i = 0; i < 8; i++) { v[7] = (WCHAR)('0' + i); fwvar(v); } }

  ps("--- [P7] Chargement du BCD en ruche machine ---\r\n");
  tryload(L"BCDPROBE1", L"X:\\diag\\BCD.x");
  tryload(L"BCDPROBE2", L"C:\\bcdtest\\BCD");
  tryload(L"BCDPROBE3", L"S:\\EFI\\Microsoft\\Boot\\BCD");
  if (syspart[0]) { wcpy(t, L"\\\\?\\GLOBALROOT"); wcat(t, syspart); wcat(t, L"\\EFI\\Microsoft\\Boot\\BCD"); tryload(L"BCDPROBE4", t); }
  ps("=== fin bcdprobe ===\r\n");
  ExitProcess(0);
}
