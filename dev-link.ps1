# dev-link.ps1 - point the registered ASIO driver at the DLL built in this repo.
#
# Why this exists: the driver is registered machine-wide under
# HKLM\SOFTWARE\ASIO\new_ASIO, and its COM class points at
# C:\Program Files\Common Files\ASIO\new_ASIO64.dll. Replacing that file needs
# admin, so every build would need a UAC prompt - useless for a dev loop.
#
# Windows resolves a COM class in this order: HKCU\Software\Classes\CLSID
# first, then HKLM\Software\Classes\CLSID. Writing the per-user key needs no
# privileges and wins over the machine-wide one, so a host that loads the
# driver by CLSID picks up the DLL in this repo instead. HKLM is never touched.
#
#   .\dev-link.ps1            point at the repo DLL (per-user override)
#   .\dev-link.ps1 -Status    show which DLL a host would load
#   .\dev-link.ps1 -Unlink    remove the override, back to Program Files
param(
    [switch]$Status,
    [switch]$Unlink
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$clsid = '{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'
$repoDll = Join-Path $here 'new_ASIO64.dll'

$userKey = "HKCU:\Software\Classes\CLSID\$clsid\InprocServer32"
$hkcrKey = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32"
$hklmKey = "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\$clsid\InprocServer32"

function Show-Status {
    $effective = $null
    if (Test-Path $hkcrKey) {
        $effective = (Get-ItemProperty $hkcrKey -ErrorAction SilentlyContinue).'(default)'
    }
    $machine = $null
    if (Test-Path $hklmKey) {
        $machine = (Get-ItemProperty $hklmKey -ErrorAction SilentlyContinue).'(default)'
    }
    $user = $null
    if (Test-Path $userKey) {
        $user = (Get-ItemProperty $userKey -ErrorAction SilentlyContinue).'(default)'
    }

    Write-Host "driver CLSID : $clsid"
    Write-Host "machine-wide : $machine"
    if ($user) {
        Write-Host "user override: $user" -ForegroundColor Cyan
    } else {
        Write-Host "user override: (none)"
    }
    Write-Host "host loads   : $effective" -ForegroundColor Green

    if ($effective -and (Test-Path $effective)) {
        $f = Get-Item $effective
        Write-Host "  file       : $($f.Length) bytes, $($f.LastWriteTime)"
    } elseif ($effective) {
        Write-Host "  file       : MISSING" -ForegroundColor Red
    }

    $asio = 'HKLM:\SOFTWARE\ASIO\new_ASIO'
    if (Test-Path $asio) {
        Write-Host "ASIO key     : registered (HKLM\SOFTWARE\ASIO\new_ASIO)"
    } else {
        Write-Host "ASIO key     : NOT registered - run Install.cmd once" -ForegroundColor Yellow
    }
}

if ($Status) { Show-Status; return }

if ($Unlink) {
    if (Test-Path $userKey) {
        Remove-Item -Path "HKCU:\Software\Classes\CLSID\$clsid" -Recurse -Force
        Write-Host "removed the per-user override; hosts load the machine-wide DLL again"
    } else {
        Write-Host "no per-user override to remove"
    }
    Show-Status
    return
}

if (-not (Test-Path $repoDll)) {
    throw "no build in this repo yet: $repoDll (run build.ps1 -NoInstall first)"
}

New-Item -Path $userKey -Force | Out-Null
Set-ItemProperty -Path $userKey -Name '(default)' -Value $repoDll
Set-ItemProperty -Path $userKey -Name 'ThreadingModel' -Value 'Both'
Write-Host "linked: driver now loads $repoDll" -ForegroundColor Green
Show-Status
