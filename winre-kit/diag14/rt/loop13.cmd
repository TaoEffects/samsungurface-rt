@echo off
rem 10 tours (~5-6 min, tactile a tester) puis redemarrage demande a Windows.
for /l %%i in (1,1,10) do call :tour %%i
set F=C:\diag\tour13.txt
echo ===== REBOOT DEMANDE : %DATE% %TIME% ===== > %F%
C:\diag\usblogw.exe %F%
shutdown /r /t 5 /f
exit /b 0
:tour
set F=C:\diag\tour13.txt
echo ===== TOUR13 %1 : %DATE% %TIME% ===== > %F%
C:\diag\devstat.exe >> %F% 2>&1
sc query rmi4hid >> %F% 2>&1
sc query mshidkmdf >> %F% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\EXYN5020 /s /v Service >> %F% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\PNP0C40 /s /v Service >> %F% 2>&1
tasklist >> %F% 2>&1
wevtutil qe System /c:10 /rd:true /f:text >> %F% 2>&1
echo ===== FIN TOUR13 %1 ===== >> %F%
C:\diag\usblogw.exe %F%
ping -n 31 127.0.0.1 >nul
exit /b 0
