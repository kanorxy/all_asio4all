# install-hooks.ps1 - installs the repo's git hooks into .git\hooks.
#
# .git\hooks is not part of the repository, so a fresh clone gets no hooks.
# The tracked copies live in tools\hooks\ and this script copies them across.
# Run it once after cloning, or after a hook changes:
#
#   powershell -ExecutionPolicy Bypass -File .\tools\install-hooks.ps1
#
# What the hook does: on a branch switch (git checkout <branch>, git switch),
# post-checkout rebuilds new_ASIO64.dll and new_ASIO_tray.exe in the background
# and writes the result to build-hook.log in the repo root. It never installs
# into Program Files - that needs admin, and a hook cannot answer a UAC prompt.
# Set ASIO_NO_HOOK=1 to skip a rebuild for one checkout.

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
$repo = Split-Path -Parent $here
$src  = Join-Path $here 'hooks'

if (-not (Test-Path $src)) { throw "no hooks folder at $src" }

$gitDir = Join-Path $repo '.git'
if (-not (Test-Path $gitDir)) { throw "not a git repository: $repo" }

# Worktrees and submodules keep .git as a file pointing elsewhere.
if (-not (Test-Path $gitDir -PathType Container)) {
    $line = Get-Content $gitDir -TotalCount 1
    if ($line -match '^gitdir:\s*(.+)$') {
        $gitDir = Join-Path $repo $Matches[1].Trim()
    }
}

$dst = Join-Path $gitDir 'hooks'
if (-not (Test-Path $dst)) { New-Item -ItemType Directory -Force -Path $dst | Out-Null }

Get-ChildItem $src -File | ForEach-Object {
    $target = Join-Path $dst $_.Name
    Copy-Item $_.FullName $target -Force
    Write-Host "installed: $($_.Name)"
}

Write-Host ""
Write-Host "Hooks are in place. Switch a branch to test:"
Write-Host "  git checkout main"
Write-Host "  Get-Content .\build-hook.log -Tail 20"
