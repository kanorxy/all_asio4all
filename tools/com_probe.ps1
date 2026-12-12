# com_probe.ps1 - proves the driver COM class actually loads from the path the
# per-user override points at, the same way an ASIO host resolves it.
#
# An ASIO host does: read HKLM\SOFTWARE\ASIO\<name>\CLSID, CoCreateInstance that
# CLSID, then QueryInterface for the CLSID itself. This does the same and then
# calls nothing else - it only proves the DLL loads and hands out an object.
$ErrorActionPreference = 'Stop'

$clsid = [Guid]'{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}'

$asioKey = 'HKLM:\SOFTWARE\ASIO\new_ASIO'
if (-not (Test-Path $asioKey)) { throw "ASIO registration missing: $asioKey" }
$registered = (Get-ItemProperty $asioKey).CLSID
Write-Output "ASIO key CLSID : $registered"

$override = 'HKCU:\Software\Classes\CLSID\{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}\InprocServer32'
if (Test-Path $override) {
    Write-Output "user override  : $((Get-ItemProperty $override).'(default)')"
} else {
    Write-Output "user override  : none"
}

$type = [Type]::GetTypeFromCLSID($clsid)
Write-Output "COM type       : $($type.FullName)"

try {
    $obj = [Activator]::CreateInstance($type)
    Write-Output "instance       : OK ($($obj.GetType().FullName))"
    [void][Runtime.InteropServices.Marshal]::ReleaseComObject($obj)
    Write-Output "released       : OK"
} catch {
    Write-Output "instance       : FAILED - $($_.Exception.Message)"
    exit 1
}

# Which module did the process actually map? That is the real answer to
# "am I running the DLL I just built".
$proc = Get-Process -Id $PID
$loaded = $proc.Modules | Where-Object { $_.ModuleName -like 'new_ASIO64*' }
if ($loaded) {
    foreach ($m in $loaded) { Write-Output "mapped module  : $($m.FileName)" }
} else {
    Write-Output "mapped module  : not found in this process"
}
