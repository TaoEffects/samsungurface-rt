@echo off
setlocal EnableDelayedExpansion
rem samsungurface v7 (Claude) : diagnostic du BCD systeme (implicite vs explicite). Lecture seule.
set R=X:\diag\report.txt
echo === DIAG v7 BCD : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
echo --- diskpart : S sur partition 1 (ESP 0xEF), W sur partition 2 --- >> %R%
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [1] bcdedit /enum all (magasin SYSTEME implicite) --- >> %R%
bcdedit /enum all >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [2] bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum {bootmgr} (explicite) --- >> %R%
bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [3] HKLM\BCD00000000 charge ? --- >> %R%
reg query HKLM\BCD00000000\Description >> %R% 2>&1
echo --- [3b] hivelist --- >> %R%
reg query HKLM\SYSTEM\CurrentControlSet\Control\hivelist >> %R% 2>&1
echo --- [4] Control : SystemBootDevice / FirmwareBootDevice / SystemStartOptions --- >> %R%
reg query HKLM\SYSTEM\CurrentControlSet\Control /v SystemBootDevice >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control /v FirmwareBootDevice >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control /v SystemStartOptions >> %R% 2>&1
reg query HKLM\SYSTEM\Setup /v SystemPartition >> %R% 2>&1
echo --- [5] bcdedit /enum firmware --- >> %R%
bcdedit /enum firmware >> %R% 2>&1
echo --- [6] mountvol --- >> %R%
mountvol >> %R% 2>&1
echo --- [7] bcdedit /sysstore S: puis /enum {bootmgr} --- >> %R%
bcdedit /sysstore S: >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [8] fichiers BCD sur l ESP --- >> %R%
dir /a S:\EFI\Microsoft\Boot\BCD* >> %R% 2>&1
echo ===== FIN RAPPORT v7 ===== >> %R%
X:\diag\usblogw.exe %R%
cmd /k echo Rapport v7 envoye par USB.
