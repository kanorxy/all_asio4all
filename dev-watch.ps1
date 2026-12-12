# dev-watch.ps1 - rebuild new_ASIO whenever a source file changes.
#
# The dev-loop counterpart of build.ps1. It builds with -NoInstall and, when
# the driver is linked per-user (see dev-link.ps1), the host picks up the new
# DLL from this repo on its next load - no admin, no UAC prompt, no copying
# into Program Files.
#
#   .\dev-watch.ps1                 watch src\ and rebuild on change
#   .\dev-watch.ps1 -Run            also restart the tray app after each build
#   .\dev-watch.ps1 -Once           build once and exit (no watching)
#   .\dev-watch.ps1 -Interval 1     poll every second (default 1.5)
#
# Ctrl+C stops it. A build already running is never started twice: changes that
# land mid-build set a pending flag and trigger one more build afterwards, so a
# burst of saves collapses into a single rebuild.
#
# A running ASIO host keeps the DLL mapped and Windows refuses to delete a
# mapped file. build.ps1 removes the old DLL before linking, so a locked DLL
# fails the build. When that happens this script reports which process holds
# it and keeps watching, instead of claiming success.
param(
    [switch]$Run,
    [switch]$Once,
    [double]$Interval = 1.5
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$src = Join-Path $here 'src'
$build = Join-Path $here 'build.ps1'
$log = Join-Path $here 'dev-watch.log'
$dll = Join-Path $here 'new_ASIO64.dll'
$tray = Join-Path $here 'new_ASIO_tray.exe'

if (-not (Test-Path $build)) { throw "build.ps1 not found next to dev-watch.ps1" }
if (-not (Test-Path $src)) { throw "src folder not found next to dev-watch.ps1" }

# pwsh 7 first: Windows PowerShell 5.1 cannot resolve Get-FileHash in this
# environment, and build.ps1 needs it.
$shell = if (Get-Command pwsh -ErrorAction SilentlyContinue) { 'pwsh' } else { 'powershell' }

function Write-Log([string]$message, [string]$color = 'Gray') {
    $line = "$(Get-Date -Format 'HH:mm:ss') $message"
    Write-Host $line -ForegroundColor $color
    Add-Content -Path $log -Value $line
}

# Newest write time across everything the build consumes. Cheap enough to run
# every poll: a few dozen files, no content reads.
function Get-SourceStamp {
    $files = Get-ChildItem -Path $src -Recurse -File -Include *.cpp, *.h, *.rc, *.manifest, *.def
    if (-not $files) { return [datetime]::MinValue }
    ($files | Measure-Object -Property LastWriteTime -Maximum).Maximum
}

# Which processes have the repo DLL loaded. A host that loaded the driver via
# the per-user override maps this exact file, so the path is the giveaway.
function Get-DllHolders {
    $holders = @()
    foreach ($p in Get-Process) {
        try {
            foreach ($m in $p.Modules) {
                if ($m.FileName -eq $dll) { $holders += "$($p.ProcessName) (pid $($p.Id))"; break }
            }
        } catch { }   # access denied on protected processes is expected
    }
    $holders | Select-Object -Unique
}

function Invoke-Build {
    $started = Get-Date
    Write-Log "build start" 'Cyan'
    # Windows PowerShell 5.1 turns a native command's stderr into a terminating
    # NativeCommandError while ErrorActionPreference is Stop, and the linker
    # writes its expected "multiple non-default manifests" warning to stderr.
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & $shell -NoProfile -ExecutionPolicy Bypass -File $build -NoInstall 2>&1
    } finally {
        $ErrorActionPreference = $saved
    }
    $out | Add-Content -Path $log
    $secs = [math]::Round(((Get-Date) - $started).TotalSeconds, 1)

    # build.ps1 exits non-zero for a real failure, but it also exits non-zero on
    # the expected ld "multiple non-default manifests" warning. Trust the
    # artifacts and the error lines, not the exit code alone.
    $errors = $out | Where-Object {
        "$_" -match 'error:|error C\d|fatal error|undefined reference|compile failed|is denied|Access to the path'
    }
    if ($errors) {
        $locked = $errors | Where-Object { "$_" -match 'is denied|Access to the path' }
        if ($locked) {
            $holders = Get-DllHolders
            Write-Log "build BLOCKED in ${secs}s - the DLL is locked" 'Red'
            if ($holders) {
                Write-Log "  held by: $($holders -join ', ')" 'Red'
                Write-Log "  close that host (or switch it to another ASIO driver) and save a file to retry" 'Yellow'
                Write-Log "  or use .\dev-reload.ps1, which swaps a mapped DLL instead of deleting it" 'Yellow'
            } else {
                Write-Log "  no process reports the module; it may be a stale handle - retry after a moment" 'Yellow'
            }
        } else {
            Write-Log "build FAILED in ${secs}s" 'Red'
            $errors | Select-Object -First 12 | ForEach-Object { Write-Log "  $($_.ToString().Trim())" 'Red' }
        }
        return $false
    }

    if (-not (Test-Path $dll)) {
        Write-Log "build FAILED in ${secs}s - no DLL produced" 'Red'
        return $false
    }

    $f = Get-Item $dll
    Write-Log "build ok in ${secs}s - $($f.Length) bytes, $($f.LastWriteTime.ToString('HH:mm:ss'))" 'Green'

    if ($Run -and (Test-Path $tray)) {
        # The tray app is a separate process; restarting it is what makes a
        # panel change visible without touching Program Files.
        Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
            try { $_.Kill(); $_.WaitForExit(3000) } catch { }
        }
        Start-Process -FilePath $tray | Out-Null
        Write-Log "tray restarted" 'DarkGray'
    }
    return $true
}

Write-Log "=== dev-watch $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ===" 'White'
Write-Log "watching: $src"
Write-Log "interval: ${Interval}s   restart tray: $Run"

# Link check: without the per-user override an install needs admin, and the
# point of this loop is that it does not.
$linkScript = Join-Path $here 'dev-link.ps1'
if (Test-Path $linkScript) {
    $status = & $shell -NoProfile -ExecutionPolicy Bypass -File $linkScript -Status 2>&1
    $line = ($status | Select-String -Pattern 'host loads' | Select-Object -First 1)
    if ($line -and $line.Line -notmatch [regex]::Escape($here)) {
        Write-Log "WARNING: hosts do not load this repo's DLL yet." 'Yellow'
        Write-Log "         run: .\dev-link.ps1   (per-user override, no admin)" 'Yellow'
    }
}

$holders = Get-DllHolders
if ($holders) { Write-Log "note: DLL currently loaded by $($holders -join ', ')" 'DarkGray' }

$last = Get-SourceStamp
$ok = Invoke-Build
if ($Once) { if ($ok) { exit 0 } else { exit 1 } }

$pending = $false
while ($true) {
    Start-Sleep -Milliseconds ([int]($Interval * 1000))
    $stamp = Get-SourceStamp
    if ($stamp -gt $last) {
        $last = $stamp
        if ($pending) { continue }
        $pending = $true
        Start-Sleep -Milliseconds 250   # let a burst of saves settle
        $last = Get-SourceStamp
        Write-Log "change detected" 'Yellow'
        [void](Invoke-Build)
        $pending = $false
    }
}
