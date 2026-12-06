# tools\apply-manifest.ps1 - rebuild-free manifest fix for the tray exe.
#
#   1. link the exe WITHOUT our rc object (avoids ld's "multiple non-default
#      manifests" merge failure, which corrupts the resource tree),
#   2. swap the CRT's default RT_MANIFEST with src\app.manifest using the
#      official UpdateResource API (tools\update_manifest.exe),
#   3. verify the manifest landed.
param(
    [string]$Repo = (Split-Path -Parent $PSScriptRoot)
)
$ErrorActionPreference = 'Stop'

$bin = 'C:\Users\User\AppData\Local\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin'
$src = Join-Path $Repo 'src'
$out = Join-Path $Repo 'new_ASIO_tray.exe'

Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object { $_.Kill() }
Start-Sleep -Milliseconds 500
if (Test-Path $out) { Remove-Item $out -Force }

$traySources = @(
    (Join-Path $src 'TrayApp.cpp'),
    (Join-Path $src 'ControlPanel.cpp'),
    (Join-Path $src 'ui.cpp'),
    (Join-Path $src 'Settings.cpp')
)
& "$bin\g++.exe" -std=c++17 -O2 -mwindows -municode -o $out $traySources `
    -lole32 -luuid -lcomctl32 -lshell32 -luser32 -lgdi32 -ladvapi32 -lksuser `
    -static -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw "link failed (exit $LASTEXITCODE)" }
Write-Host "linked: $out"

& (Join-Path $PSScriptRoot 'update_manifest.exe') $out (Join-Path $src 'app.manifest')
if ($LASTEXITCODE -ne 0) { throw "manifest update failed (exit $LASTEXITCODE)" }

Write-Host "--- manifest check:"
& "$bin\strings.exe" $out | Select-String 'Common-Controls|requestedExecutionLevel|dpiAware'