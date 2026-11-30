<#
.SYNOPSIS
Launch the existing deployed ArtemisSDR-NXT Windows application without building.

.EXAMPLE
.\launch-artemissdr-nxt.ps1

.EXAMPLE
.\launch-artemissdr-nxt.ps1 -Restart
#>
[CmdletBinding()]
param(
    [string]$OutputDir,
    [switch]$Restart
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutputDir) {
    $OutputDir = [IO.Path]::GetFullPath(
        (Join-Path $repo "..\..\output\ArtemisSDR-NXT"))
}

$executable = Join-Path $OutputDir "ArtemisSDR-NXT.exe"
if (-not (Test-Path -PathType Leaf $executable)) {
    throw "Deployed application not found at $executable. Run .\rebuild-and-launch.ps1 -NoLaunch first."
}

$running = @(Get-Process ArtemisSDR-NXT -ErrorAction SilentlyContinue)
if ($running.Count -gt 0) {
    if (-not $Restart) {
        $pids = ($running.Id -join ", ")
        Write-Host "ArtemisSDR-NXT is already running (PID $pids). Use -Restart to restart it." -ForegroundColor Yellow
        exit 0
    }
    $running | Stop-Process -Force
    $running | Wait-Process -ErrorAction SilentlyContinue
}

$process = Start-Process -FilePath $executable `
    -WorkingDirectory $OutputDir -PassThru
Write-Host "ArtemisSDR-NXT launched (PID $($process.Id))" -ForegroundColor Green
