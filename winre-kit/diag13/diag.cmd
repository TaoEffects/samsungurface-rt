@echo off
setlocal EnableDelayedExpansion
rem samsungurface v13 (Claude 12/12) : fin de v12 sans findstr. rmi4probe -> rmi4hid (patch 04), redetection, test de reboot + boutons.
set R=X:\diag\report.txt
echo === DIAG v13 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] pilotes en place (attendu : nouveaux dwc3/sd) --- >> %R%
dir C:\Windows\System32\drivers\exynos*.sys >> %R% 2>&1
dir C:\diag\bak12 >> %R% 2>&1
echo --- [2] paquets DISM --- >> %R%
dism /Image:C:\ /Get-Drivers /Format:Table > X:\diag\drv.txt 2>&1
type X:\diag\drv.txt >> %R%
set OEMP=
set OEMH=
for /f "usebackq tokens=1,2 delims=| " %%a in ("X:\diag\drv.txt") do (
  if /i "%%b"=="rmi4probe.inf" set OEMP=!OEMP! %%a
  if /i "%%b"=="rmi4hid.inf" set OEMH=!OEMH! %%a
)
echo rmi4probe=[!OEMP!] rmi4hid=[!OEMH!] >> %R%
for %%o in (!OEMP! !OEMH!) do (
  echo retrait %%o >> %R%
  dism /Image:C:\ /Remove-Driver /Driver:%%o >> %R% 2>&1
)
echo --- [3] ajout rmi4hid corrige --- >> %R%
dism /Image:C:\ /Add-Driver /Driver:X:\diag\new\rmi4hid\rmi4hid.inf /ForceUnsigned >> %R% 2>&1
dism /Image:C:\ /Get-Drivers /Format:Table >> %R% 2>&1
echo --- [4] registre : redetection EXYN5020 + diagnostic au demarrage --- >> %R%
xcopy /y X:\diag\rt\*.* C:\diag\ >> %R% 2>&1
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\ControlSet001\Enum\ACPI\EXYN5020 /s >> %R% 2>&1
reg delete HKLM\OFFSYS\ControlSet001\Enum\ACPI\EXYN5020 /f >> %R% 2>&1
echo code delete-enum !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\ControlSet001\Enum\ACPI\PNP0C40 /s >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start13.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Services\rmi4hid >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo ===== FIN RAPPORT v13 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
