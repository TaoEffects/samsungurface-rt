<#
.SYNOPSIS
  One-command diagnostic log extractor for Samsung Galaxy Tab S 10.5 LTE (SM-T805Y).
  Automatically detects UEFI USB debug (1209:0001) or TWRP ADB and saves a complete
  timestamped bundle under ".\logs\bundle-YYYYMMDD-HHMMSS\".
#>
param(
    [switch]$NoScreen,
    [string]$Serial = ''
)

$ErrorActionPreference = 'Continue'
$usbip   = 'C:\Program Files\usbipd-win\usbipd.exe'
$projWin = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$projWsl = (wsl -- wslpath -a $projWin).Trim()
$ts      = Get-Date -Format 'yyyyMMdd-HHmmss'
$outWin  = Join-Path $projWin "logs\bundle-$ts"
$outWsl  = "$projWsl/logs/bundle-$ts"

New-Item -ItemType Directory -Force -Path $outWin | Out-Null

function Get-UefiBusId {
    if (-not (Test-Path $usbip)) { return $null }
    foreach ($ln in (& $usbip list 2>&1)) {
        if ($ln -match '^\s*(\d+-\d+)\s+1209:0001\b') { return $Matches[1] }
    }
    return $null
}

function Get-AdbSerial {
    if ($Serial) { return $Serial }
    foreach ($ln in (adb devices 2>&1)) {
        if ($ln -match '^(\S+)\s+(recovery|device)$') { return $Matches[1] }
    }
    return $null
}

function Ensure-WslRunning {
    $running = wsl --list --running --quiet 2>&1 | Where-Object { $_.Trim() -ne '' }
    if (-not $running) {
        Start-Process -FilePath 'wsl.exe' -ArgumentList '--', 'sleep', '300' -WindowStyle Hidden
        Start-Sleep -Seconds 3
    }
}

$bus = Get-UefiBusId
if ($bus) {
    Write-Host "[UEFI] Detected SM-T805Y UEFI debug on busid $bus"
    Ensure-WslRunning
    $state = ((& $usbip list 2>&1) | Select-String -Pattern "^\s*$bus\s+1209:0001") -join "`n"
    if ($state -match 'Not shared') { & $usbip bind --busid $bus 2>&1 | Out-Host }
    if ($state -notmatch 'Attached') { & $usbip attach --wsl --busid $bus 2>&1 | Out-Host }
    Start-Sleep -Seconds 2

    $extra = @()
    if ($NoScreen) { $extra += '--no-screen' }
    wsl -- python3 "$projWsl/scripts/extract_logs.py" --out "$outWsl" @extra
    exit $LASTEXITCODE
}

$adbSer = Get-AdbSerial
if ($adbSer) {
    Write-Host "[TWRP/ADB] Detected device ($adbSer) - extracting battery, thermal, recovery & WinPE logs..."

    $batInfo = adb -s $adbSer shell '
        echo "=== BATTERY ==="
        for f in capacity voltage_now current_now current_avg status health temp batt_temp; do
            [ -r "/sys/class/power_supply/battery/$f" ] && echo "$f=$(cat /sys/class/power_supply/battery/$f)"
        done
        echo "=== THERMAL ZONES ==="
        for z in /sys/class/thermal/thermal_zone*; do
            [ -d "$z" ] && echo "$(basename $z): type=$(cat $z/type 2>/dev/null) temp=$(cat $z/temp 2>/dev/null)"
        done
        echo "=== BOOT AND WINPE SHA256 ==="
        readlink -f /dev/block/platform/dw_mmc.0/by-name/BOOT
        sha256sum /external_sd/sources/boot.wim /external_sd/EFI/Microsoft/Boot/BCD /external_sd/startup.nsh 2>/dev/null
    '
    $batInfo | Out-File -Encoding utf8 (Join-Path $outWin 'twrp-telemetry.txt')
    Write-Host ($batInfo -join "`n")

    adb -s $adbSer pull /tmp/recovery.log (Join-Path $outWin 'recovery.log') 2>&1 | Out-Null
    adb -s $adbSer pull /proc/last_kmsg (Join-Path $outWin 'last_kmsg.txt') 2>&1 | Out-Null

    $hasWinLogs = (adb -s $adbSer shell 'if [ -d /external_sd/winpe_logs ]; then echo YES; else echo NO; fi').Trim()
    if ($hasWinLogs -eq 'YES') {
        Write-Host 'Pulling /external_sd/winpe_logs...'
        adb -s $adbSer pull /external_sd/winpe_logs (Join-Path $outWin 'winpe_logs') 2>&1 | Out-Host
    }

    Write-Host "TWRP log bundle saved to: $outWin"
    exit 0
}

Write-Host 'No SM-T805Y found in UEFI (1209:0001) or TWRP/ADB. Connect the tablet and re-run.'
exit 1
