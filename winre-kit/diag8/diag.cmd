@echo off
setlocal EnableDelayedExpansion
rem samsungurface v8 (Claude) : BCD systeme regenere par bcdboot (Windows), puis reglages samsungurface.
set R=X:\diag\report.txt
echo === v8 BCDBOOT : %DATE% %TIME% === > %R%
for %%n in (exynosdwc3 exynossd) do drvload X:\drivers\%%n\%%n.inf >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 10
diskpart /s X:\diag\assign.txt >> %R% 2>&1
cscript //nologo X:\diag\sleep.vbs 3
set S=
for %%v in (C D E F G H I S) do if exist %%v:\EFI\Microsoft\Boot\BCD set S=%%v:
echo Partition systeme = !S! >> %R%
if "!S!"=="" goto fin
if not exist W:\Windows\System32\config\SYSTEM ( echo W: absent >> %R% & goto fin )
copy /y !S!\EFI\Microsoft\Boot\BCD !S!\EFI\Microsoft\Boot\BCD.avant-bcdboot >> %R% 2>&1
copy /y !S!\EFI\Boot\bootarm.efi !S!\EFI\Boot\bootarm.efi.avant-bcdboot >> %R% 2>&1
echo --- bcdboot --- >> %R%
bcdboot W:\Windows /s !S! /f UEFI /v >> %R% 2>&1
echo bcdboot code !ERRORLEVEL! >> %R%
set B=!S!\EFI\Microsoft\Boot\BCD
bcdedit /store !B! /set {default} testsigning on >> %R% 2>&1
bcdedit /store !B! /set {default} nointegritychecks on >> %R% 2>&1
bcdedit /store !B! /set {default} bootstatuspolicy IgnoreAllFailures >> %R% 2>&1
bcdedit /store !B! /set {default} recoveryenabled No >> %R% 2>&1
bcdedit /store !B! /timeout 3 >> %R% 2>&1
echo --- BCD final --- >> %R%
bcdedit /store !B! /enum all >> %R% 2>&1
echo --- test magasin systeme implicite --- >> %R%
bcdedit /enum {bootmgr} >> %R% 2>&1
echo code implicite !ERRORLEVEL! >> %R%
dir /a !S!\EFI\Boot !S!\EFI\Microsoft\Boot >> %R% 2>&1
:fin
echo ===== FIN RAPPORT v8 ===== >> %R%
X:\diag\usblogw.exe %R%
cmd /k echo Rapport v8 envoye.
