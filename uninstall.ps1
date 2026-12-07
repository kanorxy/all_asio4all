# uninstall.ps1 - removes new_ASIO from the PC completely.
#
# Removes: driver registration (HKLM + HKCR), the DLL and every backup copy
# left by updates (.old_*, .inuse_*, .removed_*, .crashbak), the tray app,
# its autostart entry and folder, the user settings (HKCU\SOFTWARE\new_ASIO)
# and the debug logs.
#
# A file still held by a running host (DAW) cannot be deleted. It is renamed
# out of the way and scheduled for deletion at the next reboot, so nothing is
# left behind even then.
#
# Usage: Uninstall.cmd (asks for admin rights), or from an elevated PowerShell.
#   -KeepSettings   keep HKCU\SOFTWARE\new_ASIO (device/buffer choices)
param(
    [switch]$KeepSettings
)

$ErrorActionPreference = 'Continue'

$destDir = 'C:\Program Files\Common Files\ASIO'
$clsid   = '{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'
$script:pendingReboot = $false

Add-Type -Namespace NewAsio -Name Native -MemberDefinition @'
[DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
public static extern bool MoveFileExW(string existing, string newName, int flags);
'@
$MOVEFILE_DELAY_UNTIL_REBOOT = 0x4

# Deletes a file; if it is locked, renames it and deletes it at reboot.
function Remove-FileHard([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    try {
        Remove-Item -LiteralPath $path -Force -ErrorAction Stop
        Write-Host "deleted : $path"
        return
    } catch { }
    $target = $path
    try {
        $stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
        $target = "$path.removed_$stamp"
        Rename-Item -LiteralPath $path -NewName (Split-Path $target -Leaf) -ErrorAction Stop
    } catch { $target = $path }
    if ([NewAsio.Native]::MoveFileExW($target, $null, $MOVEFILE_DELAY_UNTIL_REBOOT)) {
        Write-Host "in use  : $path -> deleted at next reboot"
        $script:pendingReboot = $true
    } else {
        Write-Host "FAILED  : $path (close the program using it and run Uninstall again)"
    }
}

function Remove-KeyHard([string]$key, [string]$label) {
    if (Test-Path -LiteralPath $key) {
        Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $key) { Write-Host "FAILED  : $label" }
        else { Write-Host "removed : $label" }
    }
}

# ---- 1. stop the tray app so its files are free ----
Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
    try { $_.Kill(); $_.WaitForExit(3000) | Out-Null } catch { }
    Write-Host "stopped : tray app (pid $($_.Id))"
}

# ---- 2. registration first, so a half-removed driver cannot be loaded ----
Remove-KeyHard 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\new_ASIO' 'HKLM\SOFTWARE\ASIO\new_ASIO'
Remove-KeyHard "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\$clsid" "HKCR\CLSID\$clsid"
Remove-KeyHard "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Classes\CLSID\$clsid" "HKCR\WOW6432Node\CLSID\$clsid"
Remove-KeyHard "Registry::HKEY_CURRENT_USER\SOFTWARE\Classes\CLSID\$clsid" "HKCU\Classes\CLSID\$clsid"
# The ASIO key itself is shared with other drivers: drop it only if empty.
$asioRoot = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO'
if ((Test-Path $asioRoot) -and -not (Get-ChildItem $asioRoot -ErrorAction SilentlyContinue)) {
    Remove-Item $asioRoot -Force -ErrorAction SilentlyContinue
}

# ---- 3. driver DLL and every backup copy ----
if (Test-Path $destDir) {
    Get-ChildItem $destDir -Filter 'new_ASIO64.dll*' -Force -ErrorAction SilentlyContinue |
        ForEach-Object { Remove-FileHard $_.FullName }
    # Common Files\ASIO is shared with other drivers: drop it only if empty.
    if (-not (Get-ChildItem $destDir -Force -ErrorAction SilentlyContinue)) {
        Remove-Item $destDir -Force -ErrorAction SilentlyContinue
    }
}

# ---- 4. tray app, autostart, its folder (logs included) ----
$runKey = 'Registry::HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run'
if (Get-ItemProperty -Path $runKey -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue) {
    Remove-ItemProperty -Path $runKey -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue
    Write-Host "removed : autostart entry new_ASIO_tray"
}
$trayDir = Join-Path $env:LOCALAPPDATA 'new_ASIO'
if (Test-Path $trayDir) {
    Get-ChildItem $trayDir -Recurse -Force -File -ErrorAction SilentlyContinue |
        ForEach-Object { Remove-FileHard $_.FullName }
    Remove-Item $trayDir -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path $trayDir) {
        [NewAsio.Native]::MoveFileExW($trayDir, $null, $MOVEFILE_DELAY_UNTIL_REBOOT) | Out-Null
    } else {
        Write-Host "deleted : $trayDir"
    }
}

# ---- 5. user settings ----
if ($KeepSettings) {
    Write-Host "kept    : HKCU\SOFTWARE\new_ASIO (-KeepSettings)"
} else {
    Remove-KeyHard 'Registry::HKEY_CURRENT_USER\SOFTWARE\new_ASIO' 'HKCU\SOFTWARE\new_ASIO (settings)'
}

# ---- 6. debug logs ----
foreach ($log in @(
        (Join-Path $env:TEMP 'new_asio_debug.log'),
        'C:\new_asio_debug.log',
        (Join-Path $destDir 'combo_debug.log'))) {
    Remove-FileHard $log
}

Write-Host ""
if ($script:pendingReboot) {
    Write-Host "Done. Some files were in use (a DAW still had the driver loaded);"
    Write-Host "they disappear after the next reboot."
} else {
    Write-Host "Done. new_ASIO is completely removed from this PC."
}
