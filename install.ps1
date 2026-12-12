# install.ps1 - installs new_ASIO64.dll and registers it as an ASIO driver.
#
# Called by Install.cmd, which handles the elevation prompt. Can also be run
# directly from an elevated PowerShell.
#
# What it does:
#   1. copies new_ASIO64.dll to C:\Program Files\Common Files\ASIO\
#   2. registers the COM class (HKCR\CLSID\{...}\InprocServer32)
#   3. registers the driver name (HKLM\SOFTWARE\ASIO\new_ASIO)
#
# Both registrations are what every ASIO host scans for. Nothing else on the
# machine is touched: no services, no drivers, no system settings.
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$dll  = Join-Path $here 'new_ASIO64.dll'

# The root binaries are build output and are not tracked. The published copies
# are tracked in dist\ (see publish.ps1), so a fresh clone installs without a
# compiler. Prefer the root copy when it exists: that is the one just built.
if (-not (Test-Path $dll)) {
    $published = Join-Path $here 'dist\new_ASIO64.dll'
    if (Test-Path $published) {
        Write-Host "using the published build: $published"
        $dll = $published
    }
}

if (-not (Test-Path $dll)) {
    throw "new_ASIO64.dll not found next to install.ps1 and no dist\new_ASIO64.dll. Run .\build.ps1 (needs a C++ compiler) or check out a commit that includes dist\\."
}

$destDir = 'C:\Program Files\Common Files\ASIO'
$dest    = Join-Path $destDir 'new_ASIO64.dll'

if (-not (Test-Path $destDir)) {
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
}

# A running host keeps the DLL mapped. Renaming works even while it is loaded,
# so the user does not have to close their DAW just to update the driver.
if (Test-Path $dest) {
    $stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
    try {
        Rename-Item -Path $dest -NewName "new_ASIO64.dll.old_$stamp" -ErrorAction Stop
        Write-Host "previous version kept as new_ASIO64.dll.old_$stamp"
    } catch {
        Write-Host "WARNING: could not replace the existing DLL (it is in use)."
        Write-Host "         Close MorningDAW / Cubase / any ASIO host and run Install.cmd again."
        throw
    }
}

Copy-Item $dll $dest -Force
Write-Host "copied  : $dest"

# ---- registration ----
$clsid = '{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'

$clsidKey = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"
New-Item -Path $clsidKey -Force | Out-Null
Set-ItemProperty -Path $clsidKey -Name '(default)' -Value 'new_ASIO'

$inprocKey = "$clsidKey\InprocServer32"
New-Item -Path $inprocKey -Force | Out-Null
Set-ItemProperty -Path $inprocKey -Name '(default)' -Value $dest
Set-ItemProperty -Path $inprocKey -Name 'ThreadingModel' -Value 'Both'

$asioKey = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\new_ASIO'
New-Item -Path $asioKey -Force | Out-Null
Set-ItemProperty -Path $asioKey -Name 'CLSID' -Value $clsid
Set-ItemProperty -Path $asioKey -Name 'Description' -Value 'new_ASIO'

Write-Host "registered: HKLM\SOFTWARE\ASIO\new_ASIO -> $clsid"

# ---- tray app ----
# The panel used to be reachable only from a running ASIO host. The tray program
# keeps an icon in the notification area so settings can be opened at any time.
$traySrc = Join-Path $here 'new_ASIO_tray.exe'
if (-not (Test-Path $traySrc)) {
    $publishedTray = Join-Path $here 'dist\new_ASIO_tray.exe'
    if (Test-Path $publishedTray) { $traySrc = $publishedTray }
}
$trayDir = Join-Path $env:LOCALAPPDATA 'new_ASIO'
$trayDst = Join-Path $trayDir 'new_ASIO_tray.exe'

if (Test-Path $traySrc) {
    if (-not (Test-Path $trayDir)) { New-Item -ItemType Directory -Force -Path $trayDir | Out-Null }

    # Stop a running copy so the file can be replaced, then start the new one.
    Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
        try { $_.Kill(); $_.WaitForExit(3000) } catch { }
    }

    Copy-Item $traySrc $trayDst -Force
    Write-Host "copied  : $trayDst"

    Start-Process -FilePath $trayDst | Out-Null
    Write-Host "started : new_ASIO_tray (icon in the notification area)"
} else {
    Write-Host "note    : new_ASIO_tray.exe not in this package, skipping the tray app"
}

Write-Host ""
Write-Host "Done. In your DAW: Audio settings -> ASIO -> driver 'new_ASIO'."
Write-Host ""
Write-Host "The driver panel is now always available: click the new_ASIO icon in the"
Write-Host "notification area (it may start in the hidden-icons overflow - drag it out"
Write-Host "to keep it visible). Left click opens settings, right click opens the menu."
Write-Host ""
Write-Host "For recording what the browser plays, open Settings and tick"
Write-Host "'Record what is playing (loopback) instead of a microphone'."
Write-Host ""
Write-Host "If the driver does not appear in the list, restart the program:"
Write-Host "ASIO drivers are enumerated once at startup."
