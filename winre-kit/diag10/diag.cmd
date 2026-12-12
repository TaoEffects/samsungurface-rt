@echo off
setlocal EnableDelayedExpansion
rem samsungurface v10 (Claude, 12/12) : un seul run, observation (avis GPT) + chargements de ruche. Pas de format, pas de bcdboot.
set R=X:\diag\report.txt
echo === DIAG v10 BCD : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
echo --- [1] bcdedit implicite (reference) --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [2] diskpart : S sur ESP + detail disk --- >> %R%
diskpart /s X:\diag\assign.txt >> %R% 2>&1
diskpart /s X:\diag\detail.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [3] copies du BCD (X: RAM, C: NTFS carte) --- >> %R%
copy /y S:\EFI\Microsoft\Boot\BCD X:\diag\BCD.x >> %R% 2>&1
md C:\bcdtest >nul 2>&1
copy /y S:\EFI\Microsoft\Boot\BCD C:\bcdtest\BCD >> %R% 2>&1
echo --- [4] bcdprobe --- >> %R%
X:\diag\bcdprobe.exe >> %R% 2>&1
echo --- [5] CODEX : copie X: chargee en HKLM\BCD00000042, avant/apres System+TreatAsSystem --- >> %R%
md X:\test >nul 2>&1
copy /y S:\EFI\Microsoft\Boot\BCD X:\test\BCD >> %R% 2>&1
reg query HKLM >> %R% 2>&1
reg load HKLM\BCD00000042 X:\test\BCD >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg query HKLM\BCD00000042\Description >> %R% 2>&1
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code bcdedit-avant !ERRORLEVEL! >> %R%
reg add HKLM\BCD00000042\Description /v System /t REG_DWORD /d 1 /f >> %R% 2>&1
reg add HKLM\BCD00000042\Description /v TreatAsSystem /t REG_DWORD /d 1 /f >> %R% 2>&1
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code bcdedit-apres !ERRORLEVEL! >> %R%
reg unload HKLM\BCD00000042 >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
echo --- [6] CORRECTION ESP : sauvegarde, System=1 seul sur le vrai BCD, puis implicite --- >> %R%
md C:\bcdtest\orig >nul 2>&1
xcopy /h /y S:\EFI\Microsoft\Boot\BCD* C:\bcdtest\orig\ >> %R% 2>&1
reg load HKLM\TMPESPHIVE S:\EFI\Microsoft\Boot\BCD >> %R% 2>&1
echo code load !ERRORLEVEL! >> %R%
reg add HKLM\TMPESPHIVE\Description /v System /t REG_DWORD /d 1 /f >> %R% 2>&1
reg query HKLM\TMPESPHIVE\Description >> %R% 2>&1
reg unload HKLM\TMPESPHIVE >> %R% 2>&1
echo code unload !ERRORLEVEL! >> %R%
cscript //nologo X:\diag\sleep.vbs 2
bcdedit /enum all >> %R% 2>&1
echo code bcdedit-implicite-corrige !ERRORLEVEL! >> %R%
reg query HKLM >> %R% 2>&1
reg query HKLM\BCD00000000\Description >> %R% 2>&1
bcdedit /enum {fwbootmgr} >> %R% 2>&1
echo --- [7] bcdedit implicite apres essais --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [8] firmware : /store {fwbootmgr} et /enum firmware --- >> %R%
bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum {fwbootmgr} >> %R% 2>&1
bcdedit /enum firmware >> %R% 2>&1
echo --- [9] fichiers et attributs ESP --- >> %R%
dir /a /t:w S:\EFI\Microsoft\Boot >> %R% 2>&1
attrib S:\EFI\Microsoft\Boot\* >> %R% 2>&1
echo --- [10] registre : SystemPartition, hivelist, Control --- >> %R%
reg query HKLM\SYSTEM\Setup >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control\hivelist >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control /v FirmwareBootDevice >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control /v SystemBootDevice >> %R% 2>&1
echo ===== FIN RAPPORT v10 ===== >> %R%
X:\diag\usblogw.exe %R%
cmd /k echo Rapport v10 envoye par USB.
