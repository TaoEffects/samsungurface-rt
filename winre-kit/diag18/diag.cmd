@echo off
setlocal EnableDelayedExpansion
rem samsungurface v18 (Claude 13/12) : sonde Wi-Fi bcmwifi J1 (Gemini) + exynosbtn avec journal.
set R=X:\diag\report.txt
echo === DIAG v18 : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] ajout bcmwifi --- >> %R%
dism /Image:C:\ /Add-Driver /Driver:X:\diag\new\bcmwifi\bcmwifi.inf /ForceUnsigned >> %R% 2>&1
echo --- [2] exynosbtn.sys (journal) --- >> %R%
copy /y X:\diag\new\exynosbtn\exynosbtn.sys C:\Windows\System32\Drivers\exynosbtn.sys >> %R% 2>&1
for /d %%f in (C:\Windows\System32\DriverStore\FileRepository\exynosbtn.inf_arm_*) do copy /y X:\diag\new\exynosbtn\exynosbtn.sys "%%f\exynosbtn.sys" >> %R% 2>&1
echo --- [3] registre --- >> %R%
reg load HKLM\OFFSYS C:\Windows\System32\config\SYSTEM >> %R% 2>&1
reg query HKLM\OFFSYS\ControlSet001\Enum\ACPI\EXYN5009 /s >> %R% 2>&1
reg delete HKLM\OFFSYS\ControlSet001\Enum\ACPI\EXYN5009 /f >> %R% 2>&1
echo code delete-enum !ERRORLEVEL! >> %R%
reg query HKLM\OFFSYS\ControlSet001\Services\bcmwifi >> %R% 2>&1
reg unload HKLM\OFFSYS >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo --- [4] affichage 150 %% (profil tao) --- >> %R%
dir C:\Users >> %R% 2>&1
reg load HKU\OFFUSR C:\Users\tao\NTUSER.DAT >> %R% 2>&1
echo code load-user !ERRORLEVEL! >> %R%
reg add "HKU\OFFUSR\Control Panel\Desktop" /v LogPixels /t REG_DWORD /d 144 /f >> %R% 2>&1
reg add "HKU\OFFUSR\Control Panel\Desktop" /v Win8DpiScaling /t REG_DWORD /d 1 /f >> %R% 2>&1
reg query "HKU\OFFUSR\Control Panel\Desktop" /v LogPixels >> %R% 2>&1
reg unload HKU\OFFUSR >> %R% 2>&1
echo ===== FIN RAPPORT v18 (reboot dans 20 s) ===== >> %R%
X:\diag\usblogw.exe %R%
cscript //nologo X:\diag\sleep.vbs 20
wpeutil reboot
