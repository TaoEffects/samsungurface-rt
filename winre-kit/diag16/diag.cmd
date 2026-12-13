@echo off
setlocal EnableDelayedExpansion
rem samsungurface v16 (Claude 13/12) : pilote boutons exynosbtn (PNP0C40) + mesures CPU / carte.
set R=X:\diag\report.txt
echo === DIAG v16 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] ajout exynosbtn --- >> %R%
dism /Image:C:\ /Add-Driver /Driver:X:\diag\new\exynosbtn\exynosbtn.inf /ForceUnsigned >> %R% 2>&1
dism /Image:C:\ /Get-Drivers /Format:Table > X:\diag\drv.txt 2>&1
for /f "usebackq tokens=1,2 delims=| " %%a in ("X:\diag\drv.txt") do if /i "%%b"=="exynosbtn.inf" echo paquet %%a = exynosbtn.inf >> %R%
echo --- [2] registre --- >> %R%
xcopy /y X:\diag\rt\*.* C:\diag\ >> %R% 2>&1
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\ControlSet001\Enum\ACPI\PNP0C40 /s >> %R% 2>&1
reg delete HKLM\OFFSYS\ControlSet001\Enum\ACPI\PNP0C40 /f >> %R% 2>&1
echo code delete-enum !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\Setup >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start16.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Services\exynosbtn >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo --- [3] mesures sous WinRE --- >> %R%
X:\diag\rt\cpuspeed.exe >> %R% 2>&1
echo ===== FIN RAPPORT v16 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
