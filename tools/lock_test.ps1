# lock_test.ps1 - does a mapped DLL block replacing it?
#
# This decides whether tracking the binaries in git is safe: git checkout and
# git pull replace files in place, and Windows refuses to replace a file that a
# process has mapped as an image.
$ErrorActionPreference = 'Stop'

$dll = 'E:\Code\git\all_asio4all\new_ASIO64.dll'
$copy = Join-Path $env:TEMP 'lock_test_target.dll'
Copy-Item $dll $copy -Force

if (-not ('LockProbe' -as [type])) {
    Add-Type -Namespace '' -Name 'LockProbe' -MemberDefinition @'
[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
public static extern IntPtr LoadLibraryExW(string path, IntPtr hFile, uint flags);
[DllImport("kernel32", SetLastError = true)]
public static extern bool FreeLibrary(IntPtr hModule);
'@
}

$h = [LockProbe]::LoadLibraryExW($copy, [IntPtr]::Zero, 0)
Write-Output "mapped: $copy (handle $h)"

# 1. Can the file be deleted while mapped? (what build.ps1 does)
try {
    Remove-Item $copy -Force -ErrorAction Stop
    Write-Output "delete while mapped : OK (unexpected)"
} catch {
    Write-Output "delete while mapped : BLOCKED - $($_.Exception.Message)"
}

# 2. Can the file be overwritten in place? (what git checkout does)
try {
    Copy-Item $dll $copy -Force -ErrorAction Stop
    Write-Output "overwrite in place  : OK (unexpected)"
} catch {
    Write-Output "overwrite in place  : BLOCKED - $($_.Exception.Message)"
}

# 3. Can it be renamed? (the trick build.ps1 uses to survive an in-use DLL)
$renamed = $copy + '.renamed'
try {
    Rename-Item -Path $copy -NewName (Split-Path -Leaf $renamed) -ErrorAction Stop
    Write-Output "rename while mapped : OK -> $renamed"
    Rename-Item -Path $renamed -NewName (Split-Path -Leaf $copy) -ErrorAction Stop
} catch {
    Write-Output "rename while mapped : BLOCKED - $($_.Exception.Message)"
}

[void][LockProbe]::FreeLibrary($h)
Remove-Item $copy -Force -ErrorAction SilentlyContinue
Write-Output "done"
