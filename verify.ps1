# verify.ps1 - rebuild, run the settings-propagation tests, report state.
#
# Kept as a script so the whole check runs in one process with a stable PATH.
# It fails loudly: a build that could not replace the DLL (a host has it mapped)
# must not be reported as a successful build of the old file.
param(
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
Set-Location $here

$shim = 'C:\Users\User\AppData\Local\Temp\asio-build-shim'
if (Test-Path $shim) { $env:PATH = "$shim;$env:PATH" }

$gpp = 'C:\Users\User\AppData\Local\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\g++.exe'
$dll = Join-Path $here 'new_ASIO64.dll'
$tray = Join-Path $here 'new_ASIO_tray.exe'
$failures = @()

# Which process has the repo DLL mapped. A host that loaded the driver through
# the per-user override maps this exact file, and Windows will not let the build
# replace it.
function Get-DllHolders {
    $holders = @()
    foreach ($p in Get-Process) {
        try {
            foreach ($m in $p.Modules) {
                if ($m.FileName -eq $dll) { $holders += "$($p.ProcessName) (pid $($p.Id))"; break }
            }
        } catch { }
    }
    $holders | Select-Object -Unique
}

if (-not $SkipBuild) {
    Write-Host '=== 1. build ==='
    $started = Get-Date
    $buildOut = & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'build.ps1') -NoInstall 2>&1
    $buildOut | Where-Object { $_ -match 'built:|size :|sha256' } | ForEach-Object { Write-Host "  $_" }

    # The ld "multiple non-default manifests" warning is expected. Anything else
    # that mentions an error, or a DLL that was not actually rewritten, is not.
    $realErrors = $buildOut | Where-Object {
        $_ -match 'error:|error C\d|fatal error|undefined reference|Access to the path|is denied'
    }
    $fresh = (Test-Path $dll) -and ((Get-Item $dll).LastWriteTime -ge $started)

    if ($realErrors) {
        Write-Host '  BUILD FAILED' -ForegroundColor Red
        $realErrors | Select-Object -First 10 | ForEach-Object { Write-Host "    $_" -ForegroundColor Red }
        $holders = Get-DllHolders
        if ($holders) { Write-Host "    DLL held by: $($holders -join ', ')" -ForegroundColor Yellow }
        $failures += 'build'
    } elseif (-not $fresh) {
        Write-Host '  BUILD DID NOT PRODUCE A NEW DLL' -ForegroundColor Red
        $holders = Get-DllHolders
        if ($holders) { Write-Host "    DLL held by: $($holders -join ', ')" -ForegroundColor Yellow }
        $failures += 'build'
    } else {
        Write-Host '  build ok' -ForegroundColor Green
    }
} else {
    Write-Host '=== 1. build (skipped) ==='
}

foreach ($f in @($dll, $tray)) {
    if (Test-Path $f) {
        $i = Get-Item $f
        Write-Host ("  {0}: {1} bytes, {2}" -f $i.Name, $i.Length, $i.LastWriteTime)
    } else {
        Write-Host "  MISSING: $f" -ForegroundColor Red
        $failures += 'artifact'
    }
}

Write-Host ''
Write-Host '=== 2. exports ==='
$def = Get-Content (Join-Path $here 'src\new_ASIO.def') -Raw
$names = [regex]::Matches($def, '\b(ASIO\w+|Dll\w+)\b') | ForEach-Object { $_.Value } | Select-Object -Unique
$h = [System.Runtime.InteropServices.NativeLibrary]::Load($dll)
$missing = @()
foreach ($n in $names) {
    $x = [IntPtr]::Zero
    if (-not [System.Runtime.InteropServices.NativeLibrary]::TryGetExport($h, $n, [ref]$x)) { $missing += $n }
}
[System.Runtime.InteropServices.NativeLibrary]::Free($h)
if ($missing.Count -eq 0) {
    Write-Host "  all $($names.Count) exports resolve" -ForegroundColor Green
} else {
    Write-Host "  MISSING: $($missing -join ', ')" -ForegroundColor Red
    $failures += 'exports'
}

# Built outside the repo so the check leaves no artifacts behind.
Write-Host ''
Write-Host '=== 3. build the host stand-in ==='
$testSrc = Join-Path $here 'src\settings_watch_test.cpp'
$testExe = Join-Path $env:TEMP 'settings_watch_test.exe'
& $gpp -std=c++17 -O2 -o $testExe $testSrc -lole32 2>&1 | ForEach-Object { Write-Host "  $_" }
if (Test-Path $testExe) {
    Write-Host '  compiled' -ForegroundColor Green
} else {
    Write-Host '  COMPILE FAILED' -ForegroundColor Red
    $failures += 'test-build'
}

function Reset-Settings {
    Set-ItemProperty 'HKCU:\SOFTWARE\new_ASIO' -Name RecordOffsetMs -Value 79 -Type DWord
    Set-ItemProperty 'HKCU:\SOFTWARE\new_ASIO' -Name CaptureLoopback -Value 0 -Type DWord
}

Write-Host ''
Write-Host '=== 4. offset change -> kAsioLatenciesChanged ==='
Reset-Settings
$r1 = & $testExe $dll 5 2>&1
$r1 | ForEach-Object { Write-Host "  $_" }
$pass1 = ($r1 -match 'PASS').Count -gt 0
if (-not $pass1) { $failures += 'offset-notify' }

Write-Host ''
Write-Host '=== 5. device change -> kAsioResetRequest + reentrant reload ==='
Reset-Settings
$r2 = & $testExe $dll 8 engine 2>&1
$r2 | ForEach-Object { Write-Host "  $_" }
$pass2 = ($r2 -match 'PASS').Count -gt 0
if (-not $pass2) { $failures += 'engine-notify' }

Reset-Settings

Write-Host ''
Write-Host '=== 6. link state ==='
$link = & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'dev-link.ps1') -Status 2>&1
$link | ForEach-Object { Write-Host "  $_" }

Write-Host ''
Write-Host '=== 7. git ==='
& git --no-pager log --oneline -2 2>&1 | ForEach-Object { Write-Host "  $_" }
$dirty = & git status --porcelain 2>&1
if ($dirty) {
    Write-Host '  working tree: DIRTY' -ForegroundColor Yellow
    $dirty | ForEach-Object { Write-Host "    $_" }
} else {
    Write-Host '  working tree: clean' -ForegroundColor Green
}

Write-Host ''
if ($failures.Count -eq 0) {
    Write-Host 'RESULT: build, exports and both propagation paths pass' -ForegroundColor Green
    exit 0
} else {
    Write-Host "RESULT: FAILED - $($failures -join ', ')" -ForegroundColor Red
    exit 1
}
