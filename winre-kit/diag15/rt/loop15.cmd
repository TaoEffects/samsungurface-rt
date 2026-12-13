@echo off
rem 8 tours ~45 s apres l ouverture de session ; pas de reboot (le reset final ne marche pas encore).
for /l %%i in (1,1,8) do call :tour %%i
exit /b 0
:tour
set F=C:\diag\tour15.txt
echo ===== TOUR15 %1 : %DATE% %TIME% ===== > %F%
reg query HKLM\SYSTEM\Setup >> %F% 2>&1
dir /a C:\Users >> %F% 2>&1
tasklist /v >> %F% 2>&1
sc query TabletInputService >> %F% 2>&1
sc query AppXSvc >> %F% 2>&1
sc query ProfSvc >> %F% 2>&1
wevtutil qe Application /c:15 /rd:true /f:text >> %F% 2>&1
wevtutil qe Microsoft-Windows-TWinUI/Operational /c:15 /rd:true /f:text >> %F% 2>&1
wevtutil qe Microsoft-Windows-AppModel-Runtime/Admin /c:10 /rd:true /f:text >> %F% 2>&1
echo ===== FIN TOUR15 %1 ===== >> %F%
C:\diag\usblogw.exe %F%
ping -n 46 127.0.0.1 >nul
exit /b 0
