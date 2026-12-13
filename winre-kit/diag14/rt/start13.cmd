@echo off
reg add HKLM\SYSTEM\Setup /v SetupType /t REG_DWORD /d 0 /f
reg add HKLM\SYSTEM\Setup /v CmdLine /t REG_SZ /d "" /f
echo === start13.cmd %DATE% %TIME% === > C:\diag\start13.txt
C:\diag\usblogw.exe C:\diag\start13.txt
start "" /b cmd.exe /c C:\diag\loop13.cmd
exit /b 0
