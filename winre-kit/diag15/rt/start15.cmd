@echo off
reg add HKLM\SYSTEM\Setup /v SetupType /t REG_DWORD /d 0 /f
reg add HKLM\SYSTEM\Setup /v CmdLine /t REG_SZ /d "" /f
reg add HKLM\SYSTEM\Setup /v OOBEInProgress /t REG_DWORD /d 0 /f
set F=C:\diag\start15.txt
echo === start15.cmd %DATE% %TIME% === > %F%
powercfg /change monitor-timeout-ac 0 >> %F% 2>&1
powercfg /change monitor-timeout-dc 0 >> %F% 2>&1
powercfg /change standby-timeout-ac 0 >> %F% 2>&1
powercfg /change standby-timeout-dc 0 >> %F% 2>&1
powercfg /hibernate off >> %F% 2>&1
powercfg /query SCHEME_CURRENT SUB_VIDEO >> %F% 2>&1
C:\diag\usblogw.exe %F%
start "" /b cmd.exe /c C:\diag\loop15.cmd
exit /b 0
