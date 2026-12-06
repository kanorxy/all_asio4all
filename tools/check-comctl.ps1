# tools\check-comctl.ps1 - which comctl32 does the exe actually load, and
# does a manifest resource exist with the right id?
param([string]$Exe = 'E:\Code\git\all_asio4all\new_ASIO_tray.exe')
$ErrorActionPreference = 'Stop'

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class Res {
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr LoadLibraryEx(string path, IntPtr h, uint flags);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool FindResource(IntPtr h, IntPtr name, IntPtr type);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr LoadResource(IntPtr h, IntPtr r);
    [DllImport("kernel32.dll")]
    public static extern IntPtr LockResource(IntPtr r);
    [DllImport("kernel32.dll")]
    public static extern uint SizeofResource(IntPtr h, IntPtr r);
    [DllImport("kernel32.dll")]
    public static extern IntPtr GetModuleHandle(string name);
}
"@

# 1. Load the exe's dependencies the way the loader would: LOAD_AS_LIBRARY.
$h = [Res]::LoadLibraryEx($Exe, [IntPtr]::Zero, 0x00000002)  # DONT_RESOLVE_DLL_REFERENCES
Write-Host ("LoadLibraryEx -> {0} err={1}" -f $h, [Runtime.InteropServices.Marshal]::GetLastWin32Error())

# 2. Manifest resource (RT_MANIFEST=24, name "1").
$name = [Runtime.InteropServices.Marshal]::StringToHGlobalUni("1")
$r = [Res]::FindResource($h, $name, [IntPtr]24)
Write-Host ("FindResource(manifest) -> {0} err={1}" -f $r, [Runtime.InteropServices.Marshal]::GetLastWin32Error())
if ($r -ne [IntPtr]::Zero) {
    $lr = [Res]::LoadResource($h, $r)
    $sz = [Res]::SizeofResource($h, $r)
    $p = [Res]::LockResource($lr)
    $bytes = New-Object byte[] $sz
    [Runtime.InteropServices.Marshal]::Copy($p, $bytes, 0, [Math]::Min($sz, 4096))
    $text = [System.Text.Encoding]::UTF8.GetString($bytes)
    Write-Host ("manifest size {0}" -f $sz)
    Write-Host $text.Substring(0, [Math]::Min(400, $text.Length))
}

# 3. Which comctl32 is in this process? (LoadLibraryEx with DONT_RESOLVE does
#    not load deps, so do a real load in a child instead.)
$probe = @'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class M {
    [DllImport("kernel32.dll")] public static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32.dll")] public static extern int GetModuleFileName(IntPtr h, System.Text.StringBuilder s, int n);
}
"@
$h = [M]::LoadLibrary("comctl32.dll")
$sb = New-Object System.Text.StringBuilder 1024
[void][M]::GetModuleFileName($h, $sb, 1024)
$sb.ToString()
'@
Write-Host "--- plain comctl32 load (no manifest in effect):"
powershell -Command $probe