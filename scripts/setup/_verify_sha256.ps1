# Shared SHA256 verifier for setup-script downloads — supply-chain hardening (#3665).
# Dot-source this, then: Confirm-Sha256 -Path <file> -Expected <hex>
# Aborts the script (exit 1) on mismatch, so a tampered/MITM'd download never
# reaches the extract/build step.

function Confirm-Sha256 {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Expected
    )
    if (-not (Test-Path $Path)) {
        Write-Error "Confirm-Sha256: file not found: $Path"
        exit 1
    }
    # .NET directly, not Get-FileHash: in Windows PowerShell 5.1 that is a
    # script-module function, and rebuild-and-launch.ps1 runs these setup
    # scripts as powershell.exe children of a cmd wrapper. Started from
    # PowerShell 7 (or an AI-tool sandbox) that child inherits 7's
    # PSModulePath, 5.1 then resolves the 7.x Utility module first, fails to
    # load it, and Get-FileHash is "not recognized". Same fix as the
    # installer checksum in rebuild-installer.ps1 (2026-11-10).
    $sha256 = [System.Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead((Resolve-Path -LiteralPath $Path).ProviderPath)
    try {
        $actual = ([BitConverter]::ToString($sha256.ComputeHash($stream)) -replace '-', '').ToLower()
    } finally {
        $stream.Dispose()
        $sha256.Dispose()
    }
    if ($actual -ne $Expected.ToLower()) {
        Write-Error "SHA256 mismatch for $Path`n  expected: $Expected`n  actual:   $actual"
        exit 1
    }
    Write-Host "Verified SHA256 of $(Split-Path $Path -Leaf)" -ForegroundColor Green
}
