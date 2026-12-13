@echo off
rem 6 tours ~60 s : boutons a tester (Vol+, Vol-, Home, Power). Pas de reboot.
for /l %%i in (1,1,6) do call :tour %%i
exit /b 0
:tour
set F=C:\diag\tour16.txt
echo ===== TOUR16 %1 : %DATE% %TIME% ===== > %F%
sc query exynosbtn >> %F% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\PNP0C40 /s /v Service >> %F% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\PNP0C40 /s /v ConfigFlags >> %F% 2>&1
C:\diag\devstat.exe >> %F% 2>&1
echo ===== FIN TOUR16 %1 ===== >> %F%
C:\diag\usblogw.exe %F%
ping -n 61 127.0.0.1 >nul
exit /b 0
