#!/usr/bin/env bash
set -euo pipefail

# WSL/Git-Bash wrapper for launching the existing native Windows deployment.
# All arguments are forwarded, for example: ./launch-artemissdr-nxt.sh -Restart

repo_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
script_path="$repo_dir/launch-artemissdr-nxt.ps1"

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

echo "This script launches the Windows application and requires WSL/Git Bash with powershell.exe, or PowerShell 7." >&2
exit 1
