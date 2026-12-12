# publish.ps1 - copy the built binaries into dist\ so a fresh clone can install
# without a compiler.
#
# Why dist\ and not the repo root:
#   The root binaries are build output and stay in .gitignore. A tracked binary
#   in the root turns every rebuild into a dirty working tree, which is exactly
#   why e7baf67 stopped tracking them. dist\ is the opposite: it only changes
#   when someone deliberately publishes, so `git status` stays honest.
#
#   There is a second, harder reason. The per-user dev override (dev-link.ps1)
#   points hosts at the DLL in the repo root. Windows refuses to overwrite a
#   mapped image, so while a host has that DLL loaded a `git checkout` that
#   touches it fails. Keeping the tracked copy in dist\ means a checkout never
#   has to replace a file a running host is holding.
#
#   The build is not byte-for-byte reproducible: .text is identical between two
#   builds, but .rdata and the debug sections differ (linker-generated values),
#   so a rebuild always produces a different SHA-256. Publishing is therefore an
#   explicit act, never a side effect.
#
#   .\publish.ps1              copy the current build into dist\
#   .\publish.ps1 -Build       rebuild first, then publish
#   .\publish.ps1 -Check       report whether dist\ matches the current build
param(
    [switch]$Build,
    [switch]$Check
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$dist = Join-Path $here 'dist'
$shell = (Get-Process -Id $PID).Path

$artifacts = @('new_ASIO64.dll', 'new_ASIO_tray.exe')

if ($Build) {
    Write-Host '=== build ==='
    $started = Get-Date
    # Windows PowerShell 5.1 turns a native command's stderr into a terminating
    # NativeCommandError while ErrorActionPreference is Stop, and the linker
    # writes its expected "multiple non-default manifests" warning to stderr.
    # Relax the preference for the call and judge the output afterwards.
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & $shell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'build.ps1') -NoInstall 2>&1
    } finally {
        $ErrorActionPreference = $saved
    }
    $out | Where-Object { "$_" -match 'built:|size :|sha256' } | ForEach-Object { Write-Host "  $_" }

    # build.ps1 exits non-zero on that same expected warning, so the exit code
    # alone is not a failure signal. Judge by the error lines and by whether the
    # artifacts were actually rewritten.
    $realErrors = $out | Where-Object {
        "$_" -match 'error:|error C\d|fatal error|undefined reference|compile failed|is denied|Access to the path'
    }
    if ($realErrors) {
        $realErrors | Select-Object -First 10 | ForEach-Object { Write-Host "  $($_.ToString().Trim())" -ForegroundColor Red }
        throw 'build failed'
    }
    foreach ($name in $artifacts) {
        $p = Join-Path $here $name
        if (-not (Test-Path $p)) { throw "build produced no $name" }
        if ((Get-Item $p).LastWriteTime -lt $started) { throw "$name was not rewritten - the build did not run" }
    }
    Write-Host '  build ok' -ForegroundColor Green
}

if (-not (Test-Path $dist)) { New-Item -ItemType Directory -Force -Path $dist | Out-Null }

$rows = @()
foreach ($name in $artifacts) {
    $src = Join-Path $here $name
    $dst = Join-Path $dist $name
    if (-not (Test-Path $src)) {
        Write-Host "missing build output: $name (run .\build.ps1 first)" -ForegroundColor Red
        exit 1
    }
    $srcHash = (Get-FileHash $src -Algorithm SHA256).Hash
    $dstHash = if (Test-Path $dst) { (Get-FileHash $dst -Algorithm SHA256).Hash } else { $null }
    $same = ($srcHash -eq $dstHash)
    $rows += [pscustomobject]@{
        Name    = $name
        Size    = (Get-Item $src).Length
        Same    = $same
        Hash    = $srcHash.Substring(0, 16)
        Src     = $src
        Dst     = $dst
    }
}

if ($Check) {
    Write-Host '=== dist vs build ==='
    foreach ($r in $rows) {
        $state = if ($r.Same) { 'up to date' } else { 'DIFFERS - run .\publish.ps1' }
        $color = if ($r.Same) { 'Green' } else { 'Yellow' }
        Write-Host ("  {0,-20} {1,10} bytes  {2}" -f $r.Name, $r.Size, $state) -ForegroundColor $color
    }
    if ($rows | Where-Object { -not $_.Same }) { exit 1 }
    exit 0
}

Write-Host '=== publish ==='
foreach ($r in $rows) {
    if ($r.Same) {
        Write-Host ("  {0,-20} unchanged" -f $r.Name) -ForegroundColor DarkGray
        continue
    }
    Copy-Item $r.Src $r.Dst -Force
    Write-Host ("  {0,-20} copied  {1} bytes  sha256 {2}..." -f $r.Name, $r.Size, $r.Hash) -ForegroundColor Green
}

Write-Host ''
Write-Host 'dist\ is tracked. Commit it when you mean to ship this build:'
Write-Host '  git add dist && git commit -m "dist: publish <what changed>"'
