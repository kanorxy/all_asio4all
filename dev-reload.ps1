# dev-reload.ps1 - the "live server" for the driver: rebuild, then make the
# driver actually reload.
#
# The hard part is not the rebuild, it is the reload. A DLL is not a process:
# new_ASIO64.dll is mapped into whatever ASIO host loaded it (MorningDAW,
# Cubase, Reaper...). No script can restart "the driver" in place, because the
# driver has no process of its own. What can be done, in order of how much it
# costs the user:
#
#   1. If nothing has the DLL mapped, there is nothing to reload. The next host
#      start picks up the new build. Done.
#   2. If a host has it mapped, the file cannot be overwritten or deleted
#      (verified: only a rename is allowed while mapped). So the driver is
#      swapped by renaming the old file aside and writing the new one in its
#      place. A host that is still running keeps the OLD image in memory - that
#      is unavoidable - but the next load gets the new one.
#   3. The host is then asked to reload through the driver's own settings
#      channel: the driver watches HKCU\SOFTWARE\new_ASIO and answers a change
#      with kAsioResetRequest, which is the documented way to make a host
#      re-create its buffers. That is the closest thing to a live reload that
#      exists for an ASIO driver.
#   4. -RestartHost additionally restarts the host processes, which is the only
#      way to get the new code into a process that already has the old image.
#
#   .\dev-reload.ps1                     rebuild and swap, no host restart
#   .\dev-reload.ps1 -RestartHost        also restart the ASIO hosts
#   .\dev-reload.ps1 -Process MorningDAW restart only these host processes
#   .\dev-reload.ps1 -NoBuild            swap the current build, do not rebuild
#   .\dev-reload.ps1 -Watch              keep watching src\ and reload on change
#   .\dev-reload.ps1 -Interval 1         poll interval for -Watch (default 1.5s)
#
# Ctrl+C stops -Watch. A burst of saves collapses into one reload.
param(
    [switch]$Watch,
    [switch]$RestartHost,
    [string[]]$Process = @(),
    [switch]$NoBuild,
    [double]$Interval = 1.5
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$src = Join-Path $here 'src'
$build = Join-Path $here 'build.ps1'
$dll = Join-Path $here 'new_ASIO64.dll'
$tray = Join-Path $here 'new_ASIO_tray.exe'
$log = Join-Path $here 'dev-reload.log'
$shell = (Get-Process -Id $PID).Path

if (-not (Test-Path $build)) { throw "build.ps1 not found next to dev-reload.ps1" }

# One reload at a time. Two hooks can fire in quick succession (a commit right
# after another, or a commit during a merge), and two reloads racing each other
# fight over the same files: one kills the tray while the other is rebuilding it,
# and build.ps1 then fails on "Access to the path ... is denied". A named mutex
# serialises them; the second waits instead of colliding.
$mutex = New-Object System.Threading.Mutex($false, 'Global\new_ASIO_dev_reload')
$haveLock = $false
try {
    $haveLock = $mutex.WaitOne([TimeSpan]::FromMinutes(5))
} catch [System.Threading.AbandonedMutexException] {
    $haveLock = $true   # the previous holder died mid-reload; take it over
}
if (-not $haveLock) {
    Write-Host 'another dev-reload is still running after 5 minutes - giving up'
    exit 1
}

function Write-Log([string]$message, [string]$color = 'Gray') {
    $line = "$(Get-Date -Format 'HH:mm:ss') $message"
    Write-Host $line -ForegroundColor $color
    Add-Content -Path $log -Value $line
}

# Which processes have THIS repo's DLL mapped. A host that loaded the driver
# through the per-user override maps this exact path, so the path is the tell.
function Get-DllHolders {
    $holders = @()
    foreach ($p in Get-Process) {
        try {
            foreach ($m in $p.Modules) {
                if ($m.FileName -eq $dll) {
                    $holders += [pscustomobject]@{ Name = $p.ProcessName; Id = $p.Id }
                    break
                }
            }
        } catch { }   # access denied on protected processes is expected
    }
    $holders
}

function Invoke-Build {
    $started = Get-Date
    # Windows PowerShell 5.1 turns a native command's stderr into a terminating
    # NativeCommandError while ErrorActionPreference is Stop, and the linker
    # writes its expected "multiple non-default manifests" warning to stderr.
    # Without this the build succeeds and the script still dies before it can
    # swap the file in.
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & $shell -NoProfile -ExecutionPolicy Bypass -File $build -NoInstall 2>&1
    } finally {
        $ErrorActionPreference = $saved
    }
    $out | Add-Content -Path $log
    $secs = [math]::Round(((Get-Date) - $started).TotalSeconds, 1)

    # build.ps1 exits non-zero on that same expected warning, so trust the error
    # lines and the artifact instead of the exit code.
    $errors = $out | Where-Object {
        "$_" -match 'error:|error C\d|fatal error|undefined reference|compile failed|is denied|Access to the path'
    }
    if ($errors) {
        $errors | Select-Object -First 8 | ForEach-Object { Write-Log "  $($_.ToString().Trim())" 'Red' }
        return $false
    }
    if (-not (Test-Path $dll)) { return $false }
    $f = Get-Item $dll
    Write-Log "build ok in ${secs}s - $($f.Length) bytes" 'Green'
    return $true
}

# Swap the DLL in place even when a host has it mapped.
#
# Windows refuses to overwrite or delete a mapped image, but it does allow a
# rename. So: move the old file aside, write the new one, and leave the old
# image to the process that still holds it. The renamed file can only be
# cleaned up once that process exits, so stale copies are swept on the next run.
function Update-DriverFile {
    $holders = Get-DllHolders
    if (-not $holders) {
        Write-Log 'no process has the DLL mapped - nothing to swap' 'DarkGray'
        return $true
    }

    $names = ($holders | ForEach-Object { "$($_.Name) (pid $($_.Id))" }) -join ', '
    Write-Log "DLL is mapped by: $names" 'Yellow'

    $stale = "$dll.inuse"
    try {
        if (Test-Path $stale) { Remove-Item $stale -Force -ErrorAction Stop }
        Rename-Item -Path $dll -NewName (Split-Path -Leaf $stale) -ErrorAction Stop
        Write-Log 'old image renamed aside (the running host keeps it in memory)' 'DarkGray'
    } catch {
        Write-Log "could not rename the mapped DLL: $($_.Exception.Message)" 'Red'
        Write-Log 'close the host, or run with -RestartHost' 'Yellow'
        return $false
    }

    # build.ps1 already produced the new DLL before this ran, so it is the file
    # that was just renamed. Rebuild it now into the free name.
    if (-not $NoBuild) {
        if (-not (Invoke-Build)) {
            Write-Log 'rebuild into the freed name FAILED - restoring the old file' 'Red'
            try {
                Remove-Item $dll -Force -ErrorAction SilentlyContinue
                Rename-Item -Path $stale -NewName (Split-Path -Leaf $dll) -ErrorAction Stop
                Write-Log 'old DLL restored' 'Yellow'
            } catch { Write-Log 'could not restore the old DLL' 'Red' }
            return $false
        }
    } else {
        # -NoBuild means "do not compile", not "leave the slot empty". The old
        # file has just been renamed away, so something has to go in its place:
        # the published copy from dist\ is the only build available.
        $published = Join-Path $here 'dist\new_ASIO64.dll'
        if (Test-Path $published) {
            Copy-Item $published $dll -Force
            Write-Log 'published copy from dist\ put in place' 'DarkGray'
        } else {
            Write-Log 'nothing to swap in: no dist\new_ASIO64.dll - restoring the old file' 'Red'
            try {
                Rename-Item -Path $stale -NewName (Split-Path -Leaf $dll) -ErrorAction Stop
                Write-Log 'old DLL restored' 'Yellow'
            } catch { Write-Log 'could not restore the old DLL' 'Red' }
            return $false
        }
    }
    return $true
}

# Ask the driver to tell its host to reload. The driver polls
# HKCU\SOFTWARE\new_ASIO and answers a change with kAsioResetRequest, which is
# the documented way to make a host re-create its buffers. Writing the same
# value twice would not register as a change, so the value is nudged.
function Request-HostReload {
    $key = 'HKCU:\SOFTWARE\new_ASIO'
    if (-not (Test-Path $key)) {
        Write-Log 'no settings key yet - start a host once so the driver writes it' 'DarkGray'
        return
    }
    $current = (Get-ItemProperty $key).BufferFrames
    if ($null -eq $current) { $current = 128 }
    # Flip between two legal sizes so the driver sees a real change, then put
    # the original back. Buffer sizes are 32..2048 in steps of 16.
    $nudge = if ($current -eq 128) { 144 } else { 128 }
    Set-ItemProperty -Path $key -Name 'BufferFrames' -Value $nudge
    Start-Sleep -Milliseconds 700      # one driver poll tick is 500 ms
    Set-ItemProperty -Path $key -Name 'BufferFrames' -Value $current
    Write-Log "asked the driver to reload (BufferFrames $current -> $nudge -> $current)" 'DarkGray'
}

function Restart-Hosts([object[]]$holders) {
    if (-not $holders) { return }
    $targets = $holders
    if ($Process.Count -gt 0) {
        $targets = $holders | Where-Object { $Process -contains $_.Name }
        if (-not $targets) {
            Write-Log "none of the holders match -Process $($Process -join ', ')" 'Yellow'
            return
        }
    }
    foreach ($h in $targets) {
        try {
            $p = Get-Process -Id $h.Id -ErrorAction Stop
            $path = $p.Path
            Write-Log "restarting $($h.Name) (pid $($h.Id))" 'Yellow'
            $p.Kill()
            $p.WaitForExit(5000) | Out-Null
            if ($path) { Start-Process -FilePath $path | Out-Null }
        } catch {
            Write-Log "  could not restart $($h.Name): $($_.Exception.Message)" 'Red'
        }
    }
}

function Invoke-Reload {
    Write-Log '--- reload ---' 'Cyan'

    $holders = Get-DllHolders
    if ($holders) {
        if ($RestartHost -or $Process.Count -gt 0) {
            # Clean path: stop the host first, then the file is free and the
            # new build goes in without any rename trickery.
            Restart-Hosts $holders
            Start-Sleep -Milliseconds 500
            if (-not $NoBuild) { [void](Invoke-Build) }
            Request-HostReload
            return
        }
        if (-not (Update-DriverFile)) { return }
    } else {
        if (-not $NoBuild) {
            if (-not (Invoke-Build)) { return }
        }
    }

    # The tray app is a separate process, so restarting it is what makes a
    # control-panel change visible. It is cheap, so it always happens.
    if (Test-Path $tray) {
        Get-Process -Name 'new_ASIO_tray' -ErrorAction SilentlyContinue | ForEach-Object {
            try { $_.Kill(); $_.WaitForExit(3000) } catch { }
        }
        Start-Process -FilePath $tray | Out-Null
        Write-Log 'tray restarted' 'DarkGray'
    }

    Request-HostReload

    $still = Get-DllHolders
    if ($still) {
        $names = ($still | ForEach-Object { "$($_.Name) (pid $($_.Id))" }) -join ', '
        Write-Log "note: $names still runs the previous image; the new build loads on its next start" 'Yellow'
        Write-Log '      use -RestartHost to force it now' 'DarkGray'
    }
}

# Sweep stale images left by a previous swap whose host has since exited.
if (Test-Path "$dll.inuse") {
    try { Remove-Item "$dll.inuse" -Force -ErrorAction Stop; Write-Log 'removed a stale .inuse image' 'DarkGray' }
    catch { Write-Log 'a stale .inuse image is still held by a running process' 'DarkGray' }
}

if (-not $Watch) {
    try {
        Invoke-Reload
    } finally {
        $mutex.ReleaseMutex()
        $mutex.Dispose()
    }
    exit 0
}

Write-Log "=== dev-reload watching $src ===" 'White'
Write-Log "interval: ${Interval}s   restart host: $($RestartHost -or $Process.Count -gt 0)"

function Get-SourceStamp {
    $files = Get-ChildItem -Path $src -Recurse -File -Include *.cpp, *.h, *.rc, *.manifest, *.def
    if (-not $files) { return [datetime]::MinValue }
    ($files | Measure-Object -Property LastWriteTime -Maximum).Maximum
}

Invoke-Reload
$last = Get-SourceStamp
$pending = $false
while ($true) {
    Start-Sleep -Milliseconds ([int]($Interval * 1000))
    $stamp = Get-SourceStamp
    if ($stamp -gt $last) {
        $last = $stamp
        if ($pending) { continue }
        $pending = $true
        Start-Sleep -Milliseconds 250      # let a burst of saves settle
        $last = Get-SourceStamp
        Write-Log 'change detected' 'Yellow'
        Invoke-Reload
        $pending = $false
    }
}
