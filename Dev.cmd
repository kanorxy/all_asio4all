@echo off
rem Dev.cmd - the development loop for new_ASIO.
rem
rem Points the registered ASIO driver at the DLL in this repo (per-user
rem override, no admin), then rebuilds it every time a file in src\ changes.
rem No UAC prompt, nothing copied into Program Files.
rem
rem   Dev.cmd            watch and rebuild
rem   Dev.cmd -Run       also restart the tray app after each build
rem   Dev.cmd -Status    show which DLL a host loads
rem   Dev.cmd -Unlink    back to the machine-wide DLL in Program Files
setlocal
cd /d "%~dp0"

set "SHELL=pwsh"
where pwsh >nul 2>&1 || set "SHELL=powershell"

if /i "%~1"=="-Status" (
    "%SHELL%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0dev-link.ps1" -Status
    goto :end
)
if /i "%~1"=="-Unlink" (
    "%SHELL%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0dev-link.ps1" -Unlink
    goto :end
)

"%SHELL%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0dev-link.ps1"
if errorlevel 1 goto :end

"%SHELL%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0dev-watch.ps1" %*

:end
echo.
pause
