/* devstat.exe : etat PnP reel (CM_Get_DevNode_Status) des noeuds ACPI samsungurface.
   ARM32 Windows RT 8.1, sans CRT. Sortie texte sur stdout (redirigeable). */
typedef unsigned short WCHAR; typedef unsigned long DWORD; typedef unsigned long ULONG;
typedef void *HANDLE; typedef int BOOL; typedef DWORD CONFIGRET; typedef DWORD DEVINST;
#define WINAPI __stdcall
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
__declspec(dllimport) CONFIGRET WINAPI CM_Locate_DevNodeW(DEVINST *, const WCHAR *, ULONG);
__declspec(dllimport) CONFIGRET WINAPI CM_Get_DevNode_Status(ULONG *, ULONG *, DEVINST, ULONG);
static HANDLE out;
static void puts_(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void hex(DWORD v) { char b[11]; b[0]='0'; b[1]='x'; for (int i=0;i<8;i++){int d=(v>>(28-4*i))&15; b[2+i]=d<10?'0'+d:'a'+d-10;} b[10]=0; puts_(b); }
static void dec(DWORD v) { char b[12]; int i=11; b[i]=0; do { b[--i]='0'+v%10; v/=10; } while (v); puts_(b+i); }
static const char *ids[] = { "HTREE\\ROOT\\0", "ACPI\\EXYN5001\\0", "ACPI\\EXYN5003\\0", "ACPI\\EXYN5002\\0",
  "ACPI\\EXYN5020\\0", "ACPI\\PNP0C40\\0", "ACPI\\EXYN5007\\0", "ACPI\\EXYN5017\\0", 0 };
void mainCRTStartup(void) {
  out = GetStdHandle((DWORD)-11);
  puts_("devstat : DN_STARTED=0x8 DN_HAS_PROBLEM=0x400 (probleme 10=echec demarrage, 28=pas de pilote, 31, 39=chargement)\r\n");
  for (int k = 0; ids[k]; k++) {
    WCHAR w[64]; int i = 0; for (; ids[k][i] && i < 63; i++) w[i] = (WCHAR)ids[k][i]; w[i] = 0;
    DEVINST dn = 0; ULONG st = 0, pb = 0;
    CONFIGRET cr = CM_Locate_DevNodeW(&dn, w, 0);
    puts_(ids[k]); puts_(" : ");
    if (cr) { puts_("CM_Locate cr="); hex(cr); puts_("\r\n"); continue; }
    cr = CM_Get_DevNode_Status(&st, &pb, dn, 0);
    if (cr) { puts_("CM_Get_DevNode_Status cr="); hex(cr); puts_("\r\n"); continue; }
    puts_("status="); hex(st); puts_((st & 8) ? " DEMARRE" : " NON-DEMARRE");
    if (st & 0x400) { puts_(" PROBLEME="); dec(pb); }
    puts_("\r\n");
  }
  ExitProcess(0);
}
