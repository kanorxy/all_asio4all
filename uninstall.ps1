# uninstall.ps1 - removes the driver and its registration.
#
# The DLL is renamed rather than deleted when a host still has it loaded, so
# the uninstall never fails halfway and leaves a broken registration behind.
$ErrorActionPreference = 'Stop'

$destDir = 'C:\Program Files\Common Files\ASIO'
$dest    = Join-Path $destDir 'new_ASIO64.dll'
$clsid   = '{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'

# ---- registration first, so a half-removed driver cannot be loaded ----
$asioKey = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\new_ASIO'
if (Test-Path $asioKey) {
    Remove-Item -Path $asioKey -Recurse -Force
    Write-Host "removed: HKLM\SOFTWARE\ASIO\new_ASIO"
}

$clsidKey = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"
if (Test-Path $clsidKey) {
    Remove-Item -Path $clsidKey -Recurse -Force
    Write-Host "removed: HKCR\CLSID\$clsid"
}

# ---- the file ----
if (Test-Path $dest) {
    try {
        Remove-Item -Path $dest -Force -ErrorAction Stop
        Write-Host "deleted: $dest"
    } catch {
        $stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
        Rename-Item -Path $dest -NewName "new_ASIO64.dll.removed_$stamp" -ErrorAction Stop
        Write-Host "DLL was in use; renamed to new_ASIO64.dll.removed_$stamp"
        Write-Host "It will be gone from the ASIO list now. Delete it after closing the host."
    }
} else {
    Write-Host "no DLL at $dest (already removed)"
}

# Leftover copies from updates are safe to drop.
Get-ChildItem $destDir -Filter 'new_ASIO64.dll.old_*' -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue }

# ---- tray app ----
$trayDir = Join-Path $env:LOCALAPPDATA 'new_ASIO'
$trayExe = Join-Path $trayDir 'new_ASIO_tray.exe'

Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
    try { $_.Kill(); $_.WaitForExit(3000) } catch { }
    Write-Host "stopped: tray app"
}

# Its autostart entry would point at a file that no longer exists.
$runKey = 'Registry::HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run'
if (Test-Path $runKey) {
    Remove-ItemProperty -Path $runKey -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue
}

if (Test-Path $trayExe) {
    try {
        Remove-Item $trayExe -Force -ErrorAction Stop
        Write-Host "deleted: $trayExe"
    } catch {
        Write-Host "could not delete $trayExe - remove it by hand after a reboot"
    }
}
if (Test-Path $trayDir) {
    # Only remove the folder when nothing else is in it.
    $left = Get-ChildItem $trayDir -Force -ErrorAction SilentlyContinue
    if (-not $left) { Remove-Item $trayDir -Force -ErrorAction SilentlyContinue }
}

Write-Host ""
Write-Host "Done. The driver settings in HKCU\SOFTWARE\new_ASIO are kept."
Write-Host "Delete that key too if you want a completely clean removal:"
Write-Host "  Remove-Item 'HKCU:\SOFTWARE\new_ASIO' -Recurse"
