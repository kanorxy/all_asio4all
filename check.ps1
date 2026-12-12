# check.ps1 - reports whether the driver is installed and what it will open.
$ErrorActionPreference = 'Continue'

$dest = 'C:\Program Files\Common Files\ASIO\new_ASIO64.dll'
$clsid = '{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'

Write-Host "=== new_ASIO check ==="
Write-Host ""

# ---- file ----
if (Test-Path $dest) {
    $f = Get-Item $dest
    Write-Host ("File        : present  ({0:N0} bytes, {1})" -f $f.Length, $f.LastWriteTime)
    Write-Host ("SHA256      : {0}" -f (Get-FileHash $dest -Algorithm SHA256).Hash)
} else {
    Write-Host "File        : MISSING - run Install.cmd" -ForegroundColor Red
}

# ---- registration ----
$asioKey = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\new_ASIO'
if (Test-Path $asioKey) {
    $v = Get-ItemProperty $asioKey
    Write-Host ("Registered  : yes  (CLSID {0})" -f $v.CLSID)
} else {
    Write-Host "Registered  : NO - run Install.cmd as administrator" -ForegroundColor Red
}

$inproc = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32"
if (Test-Path $inproc) {
    Write-Host ("COM inproc  : {0}" -f (Get-ItemProperty $inproc).'(default)')
} else {
    Write-Host "COM inproc  : MISSING - run Install.cmd as administrator" -ForegroundColor Red
}

# ---- settings ----
Write-Host ""
Write-Host "=== settings (HKCU\SOFTWARE\new_ASIO) ==="
$s = 'HKCU:\SOFTWARE\new_ASIO'
if (Test-Path $s) {
    $p = Get-ItemProperty $s
    Write-Host ("Buffer      : {0} samples" -f $p.BufferFrames)
    Write-Host ("Sample rate : {0} Hz" -f $p.SampleRate)
    Write-Host ("Force buffer: {0}" -f $(if ($p.ForceBufferSize -eq 1) { 'yes' } else { 'no' }))
    Write-Host ("Loopback    : {0}" -f $(if ($p.CaptureLoopback -eq 1) { 'ON - records what is playing' } else { 'off - records the microphone' }))
    if ($p.LoopbackDevice) {
        Write-Host ("Loopback dev: {0}" -f $p.LoopbackDevice)
    } else {
        Write-Host "Loopback dev: Default (follow Windows)"
    }
} else {
    Write-Host "no settings yet - the driver uses its defaults"
}

# ---- tray app ----
Write-Host ""
Write-Host "=== tray app ==="
$trayExe = Join-Path $env:LOCALAPPDATA 'new_ASIO\new_ASIO_tray.exe'
if (Test-Path $trayExe) {
    Write-Host ("File        : present  ({0})" -f $trayExe)
} else {
    Write-Host "File        : MISSING - run Install.cmd" -ForegroundColor Yellow
}
$trayProc = Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue
if ($trayProc) {
    Write-Host ("Running     : yes (pid {0})" -f ($trayProc | Select-Object -First 1).Id)
} else {
    Write-Host "Running     : no - start it from the Start menu or run the exe" -ForegroundColor Yellow
}
$runKey = 'Registry::HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run'
$auto = (Get-ItemProperty $runKey -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue).new_ASIO_tray
Write-Host ("Autostart   : {0}" -f $(if ($auto) { 'yes' } else { 'no' }))

# ---- what hosts see ----
Write-Host ""
Write-Host "=== ASIO drivers registered on this machine ==="
Get-ChildItem 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO' -ErrorAction SilentlyContinue |
    ForEach-Object { Write-Host ("  - {0}" -f $_.PSChildName) }

Write-Host ""
Write-Host "=== settings propagation ==="
# The driver watches HKCU and tells the host when something changes, so a panel
# edit made from the tray app reaches a running DAW. This is what proves it.
$watchTest = Join-Path $PSScriptRoot 'settings_watch_test.exe'
if (Test-Path $watchTest) {
    & $watchTest $dest 4 2>&1 | Select-Object -Last 1 | ForEach-Object { Write-Host $_ }
} else {
    Write-Host "not built - compile src\settings_watch_test.cpp to check this" -ForegroundColor Yellow
}

Write-Host ""
Write-Host "If new_ASIO is listed above but not in your program, restart the program."
Write-Host "The tray icon may sit in the Windows 11 hidden-icons overflow: click ^ by the clock."
