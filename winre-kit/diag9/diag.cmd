@echo off
setlocal EnableDelayedExpansion
rem samsungurface v9 (Claude, 12/12) : cause de 0xC0000098 sur le magasin BCD systeme (carte GPT). Lecture seule.
set R=X:\diag\report.txt
echo === DIAG v9 BCD : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
echo --- [A] bcdedit implicite AVANT diskpart --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [A2] mountvol AVANT diskpart --- >> %R%
mountvol >> %R% 2>&1
echo --- [B] diskpart : S sur partition 1 (ESP) seulement --- >> %R%
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
echo --- [C] bcdedit implicite APRES diskpart --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [D] fsutil fsinfo volumeinfo S: --- >> %R%
fsutil fsinfo volumeinfo S: >> %R% 2>&1
echo --- [E] fsutil dirty query S: --- >> %R%
fsutil dirty query S: >> %R% 2>&1
echo --- [F] chkdsk S: (lecture seule, sans /f) --- >> %R%
chkdsk S: >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [G] bcdedit /store explicite --- >> %R%
bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
cscript //nologo X:\diag\sleep.vbs 10
echo --- [H] bcdedit implicite 3e essai (10 s plus tard) --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code !ERRORLEVEL! >> %R%
echo --- [I] SystemPartition / FirmwareBootDevice --- >> %R%
reg query HKLM\SYSTEM\Setup /v SystemPartition >> %R% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control /v FirmwareBootDevice >> %R% 2>&1
echo --- [J] fichiers BCD sur l ESP --- >> %R%
dir /a S:\EFI\Microsoft\Boot\BCD* >> %R% 2>&1
echo ===== FIN RAPPORT v9 ===== >> %R%
X:\diag\usblogw.exe %R%
cmd /k echo Rapport v9 envoye par USB.
