@echo off
setlocal EnableDelayedExpansion
rem samsungurface v15 (Claude 13/12) : diagnostic Metro (CO_E_RUNAS_LOGONFAILURE) + sortie propre de l OOBE + veille ecran off.
set R=X:\diag\report.txt
echo === DIAG v15 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] profils --- >> %R%
dir /a C:\Users >> %R% 2>&1
set L=C:\Windows\System32\winevt\Logs
reg load HKLM\OFFSW C:\Windows\System32\config\SOFTWARE >> %R% 2>&1
echo code load-sw !ERRORLEVEL! >> %R%
reg query "HKLM\OFFSW\Microsoft\Windows NT\CurrentVersion\ProfileList" /s >> %R% 2>&1
reg query "HKLM\OFFSW\Microsoft\Windows NT\CurrentVersion\Winlogon" /v AutoAdminLogon >> %R% 2>&1
reg query "HKLM\OFFSW\Microsoft\Windows NT\CurrentVersion\Winlogon" /v DefaultUserName >> %R% 2>&1
reg query "HKLM\OFFSW\Microsoft\Windows NT\CurrentVersion\Winlogon" /v AutoLogonCount >> %R% 2>&1
reg query "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\Setup\State" >> %R% 2>&1
reg query "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\Policies\System" >> %R% 2>&1
reg unload HKLM\OFFSW >> %R% 2>&1
echo --- [2] journaux --- >> %R%
echo ## Application >> %R%
wevtutil qe %L%\Application.evtx /lf:true /c:40 /rd:true /f:text >> %R% 2>&1
echo ## AppXDeploymentServer >> %R%
wevtutil qe "%L%\Microsoft-Windows-AppXDeploymentServer%%4Operational.evtx" /lf:true /c:30 /rd:true /f:text >> %R% 2>&1
echo ## AppModel-Runtime >> %R%
wevtutil qe "%L%\Microsoft-Windows-AppModel-Runtime%%4Admin.evtx" /lf:true /c:20 /rd:true /f:text >> %R% 2>&1
echo ## System >> %R%
wevtutil qe %L%\System.evtx /lf:true /c:25 /rd:true /f:text >> %R% 2>&1
echo --- [3] Setup : etat puis sortie OOBE --- >> %R%
xcopy /y X:\diag\rt\*.* C:\diag\ >> %R% 2>&1
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load-sys !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\Setup >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v OOBEInProgress /t REG_DWORD /d 0 /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SystemSetupInProgress /t REG_DWORD /d 0 /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupPhase /t REG_DWORD /d 0 /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start15.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg query HKLM\OFFSYS\Setup >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo ===== FIN RAPPORT v15 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
