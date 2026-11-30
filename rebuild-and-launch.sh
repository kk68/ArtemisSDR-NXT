#!/usr/bin/env bash
set -euo pipefail

# WSL/Git-Bash wrapper for the native Windows build. All additional arguments
# are forwarded to rebuild-and-launch.ps1, for example:
#   ./rebuild-and-launch.sh -Jobs 16
#   ./rebuild-and-launch.sh -NoLaunch

repo_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
script_path="$repo_dir/rebuild-and-launch.ps1"

if command -v wslpath >/dev/null 2>&1 && command -v powershell.exe >/dev/null 2>&1; then
    windows_script="$(wslpath -w "$script_path")"
    exec powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass \
        -File "$windows_script" "$@"
fi

if command -v cygpath >/dev/null 2>&1 && command -v powershell.exe >/dev/null 2>&1; then
    windows_script="$(cygpath -w "$script_path")"
    exec powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass \
        -File "$windows_script" "$@"
fi

if command -v pwsh >/dev/null 2>&1; then
    exec pwsh -NoLogo -NoProfile -File "$script_path" "$@"
fi

echo "This script builds the Windows application and requires WSL/Git Bash with powershell.exe, or PowerShell 7." >&2
exit 1
