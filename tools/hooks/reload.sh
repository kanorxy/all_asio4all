#!/bin/sh
# reload.sh - shared body for the post-commit and post-merge hooks.
#
# Source changes mean the DLL on disk no longer matches the source, so the
# driver is rebuilt and swapped in. The heavy lifting lives in dev-reload.ps1;
# this only decides whether a reload is warranted and runs it detached so the
# commit or merge returns immediately.
#
# Set ASIO_NO_HOOK=1 to skip it (bisecting, scripted loops of commits).

[ -n "$ASIO_NO_HOOK" ] && exit 0

repo=$(git rev-parse --show-toplevel 2>/dev/null) || exit 0

# Only reload when something the build consumes actually changed. A commit that
# touches only docs or scripts must not trigger a rebuild.
changed=$(git diff-tree --no-commit-id --name-only -r HEAD 2>/dev/null)
if [ -z "$changed" ]; then
    changed=$(git diff --name-only HEAD@{1} HEAD 2>/dev/null)
fi
echo "$changed" | grep -qE '^src/.*\.(cpp|h|rc|manifest|def)$' || exit 0

log="$repo/dev-reload.log"

# pwsh 7 first, but Windows PowerShell 5.1 is fine for the scripts in this repo.
if command -v pwsh >/dev/null 2>&1; then
    shell=pwsh
else
    shell=powershell
fi

{
    echo "=== $(date '+%Y-%m-%d %H:%M:%S') source changed, reloading ==="
} >>"$log"

(
    cd "$repo" || exit 0
    "$shell" -NoProfile -ExecutionPolicy Bypass -File "$repo/dev-reload.ps1" >>"$log" 2>&1
    echo "exit=$?" >>"$log"
) >/dev/null 2>&1 &

exit 0
