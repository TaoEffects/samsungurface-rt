@echo off
reg add HKLM\SYSTEM\Setup /v SetupType /t REG_DWORD /d 0 /f
reg add HKLM\SYSTEM\Setup /v CmdLine /t REG_SZ /d "" /f
reg add HKLM\SYSTEM\Setup /v OOBEInProgress /t REG_DWORD /d 0 /f
set F=C:\diag\start17.txt
echo === start17.cmd %DATE% %TIME% === > %F%
echo NUMBER_OF_PROCESSORS=%NUMBER_OF_PROCESSORS% >> %F%
echo PROCESSOR_IDENTIFIER=%PROCESSOR_IDENTIFIER% >> %F%
C:\diag\usblogw.exe %F%
start "" /b cmd.exe /c C:\diag\loop17.cmd
exit /b 0
