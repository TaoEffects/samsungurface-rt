@echo off
rem Boucle de diagnostic : 20 tours, environ toutes les 30 s, rapport envoye par USB.
for /l %%i in (1,1,20) do call :tour %%i
exit /b 0
:tour
set F=C:\diag\tour.txt
echo ===== TOUR %1 : %DATE% %TIME% ===== > %F%
tasklist /v >> %F% 2>&1
query session >> %F% 2>&1
reg query "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon" /v AutoAdminLogon >> %F% 2>&1
dir /b C:\Users >> %F% 2>&1
wevtutil qe System /c:12 /rd:true /f:text >> %F% 2>&1
wevtutil qe Application /c:8 /rd:true /f:text >> %F% 2>&1
echo ===== FIN TOUR %1 ===== >> %F%
C:\diag\usblogw.exe %F%
ping -n 31 127.0.0.1 >nul
exit /b 0
