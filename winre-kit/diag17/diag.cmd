@echo off
setlocal EnableDelayedExpansion
rem samsungurface v17 (Claude 13/12) : halextvirt rev4 (timer 0x231, etat par coeur) + AutoReboot=0 + diagnostic nombre de CPU.
set R=X:\diag\report.txt
echo === DIAG v17 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] halextvirt rev3 -^> rev4 --- >> %R%
for %%d in (C:\Windows\System32 C:\Windows) do (
  if exist %%d\halextvirt.dll (
    echo present %%d >> %R%
    dir %%d\halextvirt.dll >> %R% 2>&1
    if not exist C:\diag\halextvirt.rev3.dll copy /y %%d\halextvirt.dll C:\diag\halextvirt.rev3.dll >> %R% 2>&1
    copy /y X:\diag\new\halextvirt.dll %%d\halextvirt.dll >> %R% 2>&1
    echo code copie !ERRORLEVEL! >> %R%
    dir %%d\halextvirt.dll >> %R% 2>&1
  )
)
echo --- [2] registre --- >> %R%
xcopy /y X:\diag\rt\*.* C:\diag\ >> %R% 2>&1
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg add HKLM\OFFSYS\ControlSet001\Control\CrashControl /v AutoReboot /t REG_DWORD /d 0 /f >> %R% 2>&1
reg add HKLM\OFFSYS\ControlSet001\Control\CrashControl /v DisplayParameters /t REG_DWORD /d 1 /f >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Control\CrashControl >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v CmdLine /t REG_SZ /d "cmd.exe /c C:\diag\start17.cmd" /f >> %R% 2>&1
reg add HKLM\OFFSYS\Setup /v SetupType /t REG_DWORD /d 2 /f >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo ===== FIN RAPPORT v17 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
