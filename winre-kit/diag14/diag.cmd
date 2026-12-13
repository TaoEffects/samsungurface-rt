@echo off
setlocal EnableDelayedExpansion
rem samsungurface v14 (Claude 12/12) : rmi4hid v05 (garde anti-tempete IRQ + journal IRQ), relance du test v13.
set R=X:\diag\report.txt
echo === DIAG v14 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] remplacement rmi4hid.sys --- >> %R%
set D=C:\Windows\System32\Drivers
dir %D%\rmi4hid.sys >> %R% 2>&1
copy /y %D%\rmi4hid.sys C:\diag\rmi4hid.sys.v13 >> %R% 2>&1
copy /y X:\diag\new\rmi4hid\rmi4hid.sys %D%\rmi4hid.sys >> %R% 2>&1
echo code copie-drivers !ERRORLEVEL! >> %R%
for /d %%f in (C:\Windows\System32\DriverStore\FileRepository\rmi4hid.inf_arm_*) do (
  echo store %%f >> %R%
  copy /y X:\diag\new\rmi4hid\rmi4hid.sys "%%f\rmi4hid.sys" >> %R% 2>&1
)
dir %D%\rmi4hid.sys >> %R% 2>&1
certutil -hashfile %D%\rmi4hid.sys SHA256 >> %R% 2>&1
echo attendu 7c2f798f96e75d94ccc4d29e8e7064faea8682c86b309507c5f9b99831b78e9b >> %R%
echo --- [2] registre : diagnostic au demarrage --- >> %R%
dir C:\diag >> %R% 2>&1
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\Setup /v CmdLine >> %R% 2>&1
reg query HKLM\OFFSYS\Setup /v SetupType >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start13.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Services\rmi4hid >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Enum\ACPI\EXYN5020 /s >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo ===== FIN RAPPORT v14 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
