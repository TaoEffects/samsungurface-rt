@echo off
rem 10 tours ~30 s : vivacite, nombre de CPU, horloge. Pas de reboot.
for /l %%i in (1,1,10) do call :tour %%i
exit /b 0
:tour
set F=C:\diag\tour17.txt
echo ===== TOUR17 %1 : %DATE% %TIME% CPU=%NUMBER_OF_PROCESSORS% ===== > %F%
tasklist /fi "CPUTIME gt 00:00:05" >> %F% 2>&1
wevtutil qe System /c:5 /rd:true /f:text >> %F% 2>&1
echo ===== FIN TOUR17 %1 ===== >> %F%
C:\diag\usblogw.exe %F%
ping -n 31 127.0.0.1 >nul
exit /b 0
