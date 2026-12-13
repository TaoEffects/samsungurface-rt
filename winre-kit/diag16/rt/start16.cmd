@echo off
reg add HKLM\SYSTEM\Setup /v SetupType /t REG_DWORD /d 0 /f
reg add HKLM\SYSTEM\Setup /v CmdLine /t REG_SZ /d "" /f
reg add HKLM\SYSTEM\Setup /v OOBEInProgress /t REG_DWORD /d 0 /f
set F=C:\diag\start16.txt
echo === start16.cmd %DATE% %TIME% === > %F%
rem bouton Power : ne rien faire tant que le reset/veille ne marchent pas
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 0 >> %F% 2>&1
powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 0 >> %F% 2>&1
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS SBUTTONACTION 0 >> %F% 2>&1
powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS SBUTTONACTION 0 >> %F% 2>&1
powercfg /setactive SCHEME_CURRENT >> %F% 2>&1
powercfg /query SCHEME_CURRENT SUB_BUTTONS >> %F% 2>&1
C:\diag\cpuspeed.exe >> %F% 2>&1
C:\diag\usblogw.exe %F%
start "" /b cmd.exe /c C:\diag\loop16.cmd
exit /b 0
