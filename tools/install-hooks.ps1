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

# reload.sh is a shared helper the hooks call, not a hook itself: git only runs
# files named after a hook event, so it is copied but never executed directly.
Write-Host ""
Write-Host "Hooks are in place:"
Write-Host "  post-checkout  rebuild after a branch switch"
Write-Host "  post-commit    rebuild + swap the driver after a src change"
Write-Host "  post-merge     same, after a merge or pull"
Write-Host ""
Write-Host "Try it:"
Write-Host "  git commit --allow-empty -m test    (no src change, no rebuild)"
Write-Host "  Get-Content .\dev-reload.log -Tail 20"
Write-Host ""
Write-Host "For a live loop that does not need commits at all:"
Write-Host "  .\dev-reload.ps1 -Watch"
