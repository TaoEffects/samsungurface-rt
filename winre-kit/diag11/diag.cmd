@echo off
setlocal EnableDelayedExpansion
rem samsungurface v11 (Claude 12/12) : installe un diagnostic en direct dans Windows RT (Setup\CmdLine), puis redemarre.
set R=X:\diag\report.txt
echo === DIAG v11 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] volume Windows --- >> %R%
dir C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo --- [2] copie des scripts vers C:\diag --- >> %R%
md C:\diag >nul 2>&1
xcopy /y X:\diag\rt\*.* C:\diag\ >> %R% 2>&1
echo --- [3] ruche SYSTEM (rejeu des journaux par Windows) --- >> %R%
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\Setup >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg query HKLM\OFFSYS\Setup /v CmdLine >> %R% 2>&1
reg query HKLM\OFFSYS\Setup /v SetupType >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo ===== FIN RAPPORT v11 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
