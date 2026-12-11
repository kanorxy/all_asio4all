# build.ps1 - rebuilds new_ASIO64.dll from src\ and installs it.
#
# The driver is a plain Win32 DLL with no external dependencies beyond the
# system libraries, so any x64 C++ compiler works. This script finds one in a
# predictable order and stops with a clear message if none is present.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File .\build.ps1
#   powershell -ExecutionPolicy Bypass -File .\build.ps1 -Debug -NoInstall
param(
    [switch]$Debug,
    [switch]$NoInstall
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$src  = Join-Path $here 'src'
if (-not (Test-Path $src)) { $src = Join-Path $here 'dbgsrc' }   # _build layout
if (-not (Test-Path $src)) { throw "source folder not found next to build.ps1" }

$sources = @(
    'AsioDriver.cpp',
    'WasapiEngine.cpp',
    'ControlPanel.cpp',
    'ui.cpp',
    'Settings.cpp',
    'Exports.cpp'
) | ForEach-Object { Join-Path $src $_ }

foreach ($f in $sources) {
    if (-not (Test-Path $f)) { throw "missing source: $f" }
}

$def = Join-Path $src 'new_ASIO.def'
if (-not (Test-Path $def)) { throw "missing export list: $def" }

# ---- find a compiler ----
function Find-Compiler {
    foreach ($name in 'g++.exe', 'clang++.exe') {
        $c = Get-Command $name -ErrorAction SilentlyContinue
        if ($c) { return @{ Kind = 'gcc'; Path = $c.Source } }
    }
    # WinGet MinGW installs, which are not always on PATH.
    $winget = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
    if (Test-Path $winget) {
        $g = Get-ChildItem $winget -Recurse -Filter 'g++.exe' -ErrorAction SilentlyContinue |
             Select-Object -First 1
        if ($g) { return @{ Kind = 'gcc'; Path = $g.FullName } }
    }
    foreach ($p in 'C:\msys64\mingw64\bin\g++.exe', 'C:\mingw64\bin\g++.exe') {
        if (Test-Path $p) { return @{ Kind = 'gcc'; Path = $p } }
    }
    $cl = Get-Command 'cl.exe' -ErrorAction SilentlyContinue
    if ($cl) { return @{ Kind = 'msvc'; Path = $cl.Source } }
    return $null
}

$cc = Find-Compiler
if (-not $cc) {
    throw "No C++ compiler found. Install MinGW-w64 (winget install BrechtSanders.WinLibs.POSIX.UCRT) or run this from a Visual Studio Developer prompt."
}
Write-Host "compiler: $($cc.Path)"

# The common-controls v6 dependency cannot be a static manifest resource:
# MinGW objects and the CRT already embed their own, ld refuses to merge a
# third one ("multiple non-default manifests") and keeps the CRT default,
# which has no comctl32 v6 dependency - so controls render unthemed. There
# is no mt.exe here either, so tools\patch-manifest.py swaps the manifest
# payload inside the finished binary after linking.
$patcher = Join-Path $here 'tools\patch-manifest.py'
$manifest = Join-Path $src 'app.manifest'
function Test-Python([string]$exe) {
    # Being on PATH is not proof that python works: the Microsoft Store stub
    # answers --version with exit 9009, and the old code then treated that as a
    # failed patch and killed the whole build.
    try {
        $null = & $exe --version 2>&1
        return ($LASTEXITCODE -eq 0)
    } catch { return $false }
}

function Patch-Manifest([string]$pe) {
    if (-not (Test-Path $patcher) -or -not (Test-Path $manifest)) { return }
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py -or -not (Test-Python $py.Source)) {
        $py = Get-Command py -ErrorAction SilentlyContinue
    }
    if (-not $py -or -not (Test-Python $py.Source)) {
        Write-Host "manifest patch skipped: no working python"
        return
    }
    & $py.Source $patcher $pe $manifest
    if ($LASTEXITCODE -ne 0) { throw "manifest patch failed for $pe" }
}

$out = Join-Path $here 'new_ASIO64.dll'
if (Test-Path $out) { Remove-Item $out -Force }

if ($cc.Kind -eq 'gcc') {
    $args = @(
        '-std=c++17', '-O2', '-shared', '-o', $out
    ) + $sources + @(
        $def,
        '-lole32', '-luuid', '-lavrt', '-lwinmm', '-lcomctl32',
        '-luser32', '-lgdi32', '-lshell32', '-lksuser',
        '-static', '-static-libgcc', '-static-libstdc++'
    )
    if ($Debug) { $args = @('-DASIO_DEBUG_LOG') + $args }
    & $cc.Path @args
    if ($LASTEXITCODE -ne 0) { throw "compile failed (exit $LASTEXITCODE)" }
} else {
    # MSVC: /LD builds a DLL, the .def supplies the export names.
    $objDir = Join-Path $here 'obj'
    New-Item -ItemType Directory -Force -Path $objDir | Out-Null
    $defs = if ($Debug) { '/DASIO_DEBUG_LOG' } else { '' }
    $linkArgs = @(
        '/nologo', '/LD', '/EHsc', '/O2', '/std:c++17', $defs, "/Fe:$out"
    ) + $sources + @(
        '/link', "/DEF:$def",
        'ole32.lib', 'uuid.lib', 'avrt.lib', 'winmm.lib', 'comctl32.lib',
        'user32.lib', 'gdi32.lib', 'shell32.lib', 'ksuser.lib'
    )
    & $cc.Path @linkArgs
    if ($LASTEXITCODE -ne 0) { throw "compile failed (exit $LASTEXITCODE)" }
}

$hash = (Get-FileHash $out -Algorithm SHA256).Hash
Write-Host "built: $out"
Write-Host "size : $((Get-Item $out).Length) bytes"
Write-Host "sha256: $hash"
Patch-Manifest $out

# ---- tray app ----
# Shares ControlPanel.cpp and Settings.cpp with the DLL, so there is one
# implementation of the settings window. -municode is required for wWinMain.
$trayOut = Join-Path $here 'new_ASIO_tray.exe'
$traySources = @(
    (Join-Path $src 'TrayApp.cpp'),
    (Join-Path $src 'ControlPanel.cpp'),
    (Join-Path $src 'ui.cpp'),
    (Join-Path $src 'Settings.cpp')
)
if (Test-Path (Join-Path $src 'TrayApp.cpp')) {
    if (Test-Path $trayOut) { Remove-Item $trayOut -Force }
    if ($cc.Kind -eq 'gcc') {
        # The RT_MANIFEST resource (src\app.rc -> src\app.manifest) carries
        # the comctl32 v6 dependency. windres compiles it to a COFF object
        # that is linked in; tools\patch-manifest.py then rewrites the
        # manifest payload so the CRT default does not win the merge.
        $rcSrc = Join-Path $src 'app.rc'
        $rcManifest = Join-Path $src 'app.manifest'
        $rcObj = Join-Path $here 'app_res.o'
        if ((Test-Path $rcSrc) -and (Test-Path $rcManifest)) {
            $windres = Join-Path (Split-Path $cc.Path) 'windres.exe'
            if (-not (Test-Path $windres)) { $windres = 'windres.exe' }
            Push-Location $src
            & $windres -O coff -i 'app.rc' -o $rcObj
            Pop-Location
            if ($LASTEXITCODE -ne 0) { throw "windres failed (exit $LASTEXITCODE)" }
        } elseif (Test-Path $rcObj) {
            Remove-Item $rcObj -Force
        }
        # Order matters: the resource object goes FIRST so ld keeps our
        # manifest and drops the CRT default. If it comes after the sources,
        # ld merges .rsrc and keeps the CRT manifest instead (no comctl32 v6
        # dependency -> unthemed v5 controls). The "multiple non-default
        # manifests" warning from ld is expected here.
        $targs = @(
            '-std=c++17', '-O2', '-mwindows', '-municode', '-o', $trayOut
        )
        if (Test-Path $rcObj) { $targs += $rcObj }
        $targs += $traySources + @(
            '-lole32', '-luuid', '-lcomctl32', '-lshell32', '-luser32',
            '-lgdi32', '-ladvapi32', '-lksuser',
            '-static', '-static-libgcc', '-static-libstdc++'
        )
        & $cc.Path @targs
        if ($LASTEXITCODE -ne 0) { throw "tray compile failed (exit $LASTEXITCODE)" }
        # The raw patcher is a fallback for exes built without the rc object;
        # with app_res.o linked first the manifest is already correct, so
        # skip it (it used to corrupt the resource tree).
        if (-not (Test-Path $rcObj)) { Patch-Manifest $trayOut }
    } else {
        $tlink = @(
            '/nologo', '/EHsc', '/O2', '/std:c++17', "/Fe:$trayOut"
        ) + $traySources + @(
            '/link', '/SUBSYSTEM:WINDOWS',
            'ole32.lib', 'uuid.lib', 'comctl32.lib', 'shell32.lib',
            'user32.lib', 'gdi32.lib', 'advapi32.lib', 'ksuser.lib'
        )
        & $cc.Path @tlink
        if ($LASTEXITCODE -ne 0) { throw "tray compile failed (exit $LASTEXITCODE)" }
    }
    Write-Host "built: $trayOut"
    Write-Host "size : $((Get-Item $trayOut).Length) bytes"
}

if ($NoInstall) { return }

# ---- install ----
# A running host keeps the DLL mapped, so the old file cannot be overwritten.
# Renaming it works even while loaded (the mapping follows the file), which
# means the user does not have to close their DAW to update the driver.
$dest = 'C:\Program Files\Common Files\ASIO\new_ASIO64.dll'
$destDir = Split-Path -Parent $dest
if (-not (Test-Path $destDir)) {
    throw "ASIO folder missing: $destDir (run Install.cmd first)"
}

if (Test-Path $dest) {
    $stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
    try {
        Rename-Item -Path $dest -NewName "new_ASIO64.dll.inuse_$stamp" -ErrorAction Stop
        Write-Host "previous dll kept as new_ASIO64.dll.inuse_$stamp"
    } catch {
        throw "cannot replace $dest - close the host program and retry. $($_.Exception.Message)"
    }
}

Copy-Item $out $dest -Force
Write-Host "installed: $dest"

# ---- install the tray app too ----
if (Test-Path $trayOut) {
    $trayDir = Join-Path $env:LOCALAPPDATA 'new_ASIO'
    if (-not (Test-Path $trayDir)) { New-Item -ItemType Directory -Force -Path $trayDir | Out-Null }
    $trayDst = Join-Path $trayDir 'new_ASIO_tray.exe'

    Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
        try { $_.Kill(); $_.WaitForExit(3000) } catch { }
    }
    Copy-Item $trayOut $trayDst -Force
    Start-Process -FilePath $trayDst | Out-Null
    Write-Host "installed: $trayDst (running in the notification area)"
}

Write-Host ""
Write-Host "Restart the host program (MorningDAW, Cubase, ...) so it loads the new DLL."
