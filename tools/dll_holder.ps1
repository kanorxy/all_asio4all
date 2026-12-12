# dll_holder.ps1 - loads new_ASIO64.dll and keeps it mapped, the way an ASIO
# host does, so the swap path in dev-reload.ps1 can be exercised for real.
#
#   powershell -File .\tools\dll_holder.ps1 -Seconds 30
#
# Prints "HOLDING <path>" once the image is mapped, then sleeps. The point is
# that the file cannot be deleted or overwritten while this runs - only renamed.
param(
    [int]$Seconds = 30,
    [string]$Dll = ''
)

$ErrorActionPreference = 'Stop'
if (-not $Dll) {
    $here = Split-Path -Parent $MyInvocation.MyCommand.Definition
    $Dll = Join-Path (Split-Path -Parent $here) 'new_ASIO64.dll'
}
if (-not (Test-Path $Dll)) { throw "no DLL at $Dll" }

if (-not ('HolderNative' -as [type])) {
    Add-Type -Namespace '' -Name 'HolderNative' -MemberDefinition @'
[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
public static extern IntPtr LoadLibraryExW(string path, IntPtr hFile, uint flags);
'@
}

$h = [HolderNative]::LoadLibraryExW($Dll, [IntPtr]::Zero, 0)
if ($h -eq [IntPtr]::Zero) {
    throw "LoadLibrary failed (win32 error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
}

Write-Output "HOLDING $Dll (handle $h) for ${Seconds}s"
Start-Sleep -Seconds $Seconds
Write-Output 'released'
