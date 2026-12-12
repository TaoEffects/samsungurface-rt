@echo off
setlocal EnableDelayedExpansion
rem samsungurface v6 (Claude, 11/12/2026) : injecte les pilotes dans le Windows RT
rem de la microSD (partition 2) avec DISM, puis rebascule le BCD sur Windows RT.
set R=X:\diag\report.txt
echo === DIAG v6 DISM : %DATE% %TIME% === > %R%
cscript //nologo X:\diag\datecheck.vbs >> %R% 2>&1
if errorlevel 1 (
  echo 12-12-2026| date >> %R% 2>&1
)
for %%n in (exynosdwc3 exynossd) do (
  echo [progression] drvload %%n
  drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
  echo drvload %%n : !ERRORLEVEL! >> %R%
)
cscript //nologo X:\diag\sleep.vbs 10
echo --- diskpart : lettre W sur la partition Windows --- >> %R%
diskpart /s X:\diag\assignw.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
dir W:\Windows\System32\config\SYSTEM >> %R% 2>&1
if not exist W:\Windows\System32\config\SYSTEM (
  echo ECHEC : partition Windows introuvable en W: >> %R%
  goto fin
)
echo --- DISM Add-Driver --- >> %R%
dism /Image:W:\ /Add-Driver /Driver:X:\drivers-boot\exynossd\exynossd.inf /ForceUnsigned /LogPath:X:\diag\dism-sd.log >> %R% 2>&1
echo dism exynossd : !ERRORLEVEL! >> %R%
for %%n in (exynosdwc3 exynosgpio exynosi2c rmi4probe) do (
  dism /Image:W:\ /Add-Driver /Driver:X:\drivers\%%n\%%n.inf /ForceUnsigned >> %R% 2>&1
  echo dism %%n : !ERRORLEVEL! >> %R%
)
echo --- DISM Get-Drivers --- >> %R%
dism /Image:W:\ /Get-Drivers >> %R% 2>&1
echo --- registre hors ligne : exynossd --- >> %R%
reg load HKLM\OFFSYS W:\Windows\System32\config\SYSTEM >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Services\exynossd /s >> %R% 2>&1
reg query HKLM\OFFSYS\DriverDatabase\DeviceIds\ACPI\EXYN5017 /s >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo --- BCD : bascule par defaut sur Windows RT --- >> %R%
for %%v in (C D E F G H) do if exist %%v:\EFI\Microsoft\Boot\BCD set FAT=%%v:
echo FAT = !FAT! >> %R%
bcdedit /store !FAT!\EFI\Microsoft\Boot\BCD /default {c8eb7d33-cafa-4bb9-a01e-b24f7b0add2f} >> %R% 2>&1
echo bcdedit : !ERRORLEVEL! >> %R%
:fin
type X:\diag\dism-sd.log >> %R% 2>nul
echo ===== FIN RAPPORT v6 ===== >> %R%
X:\diag\usblogw.exe %R%
cmd /k echo Rapport envoye par USB. Termine.
