@echo off
rem Lance par Setup\CmdLine (SYSTEM, avant la session). Remet Setup a zero puis detache la boucle de diagnostic.
reg add HKLM\SYSTEM\Setup /v SetupType /t REG_DWORD /d 0 /f
reg add HKLM\SYSTEM\Setup /v CmdLine /t REG_SZ /d "" /f
echo === start.cmd %DATE% %TIME% === > C:\diag\start.txt
reg query HKLM\SYSTEM\Setup >> C:\diag\start.txt 2>&1
C:\diag\usblogw.exe C:\diag\start.txt
start "" /b cmd.exe /c C:\diag\loop.cmd
exit /b 0
