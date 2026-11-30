<#
.SYNOPSIS
Rebuild the canonical Windows application and create a self-contained installer.
.EXAMPLE
.\rebuild-installer.ps1 -Jobs 12
.EXAMPLE
.\rebuild-installer.ps1 -IsccPath C:\Tools\InnoSetup\ISCC.exe
.EXAMPLE
.\rebuild-installer.ps1 -NoCuda
Builds and packages the CPU-only variant (see rebuild-installer-cpu.ps1).
#>
[CmdletBinding()]
param(
    [string]$QtDir = $env:QT_ROOT_DIR,
    [int]$Jobs = 0,
    [ValidatePattern('^[0-9]+[af]?(-real|-virtual)?(;[0-9]+[af]?(-real|-virtual)?)*$')]
    [string]$CudaArchitectures = "75;86;89",
    [string]$IsccPath,
    # CPU-only installer for machines without an NVIDIA GPU. Builds the
    # -NoCuda variant into its own tree (build-windows-cpu, output
    # ArtemisSDR-NXT-cpu), refuses to package an exe that still imports CUDA,
    # and names the result ...-Windows-x64-cpu-setup.exe. The canonical CUDA
    # build, deployment and installer are untouched.
    [switch]$NoCuda
)

$ErrorActionPreference = "Stop"
# An AI-tool sandbox (Codex) labels this checkout Low-integrity so its
# restricted processes can write here; urlmon then classes every file as
# Internet-zone and Windows PowerShell under the Unrestricted policy asks
# "Do you want to run" for each nested script. Process scope only, no admin.
# See docs/sunsdr/README.md, "PowerShell asks before every script".
try { Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force -ErrorAction Stop } catch { }
$repo = $PSScriptRoot
$variantSuffix = if ($NoCuda) { "-cpu" } else { "" }
$deployDir = [IO.Path]::GetFullPath((Join-Path $repo "..\..\output\ArtemisSDR-NXT$variantSuffix"))
$installerDir = Join-Path (Split-Path -Parent $deployDir) "installers"
# What the CPU variant must not contain or import. cuBLAS is what ggml's CUDA
# backend links today; the rest guards against a future toolkit change.
$cudaRuntimeNames = @("cublas64_*.dll", "cublasLt64_*.dll", "cudart64_*.dll",
    "cudnn*.dll", "cufft64_*.dll", "nvcuda.dll")

if (-not $IsccPath) {
    $onPath = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    $candidates = @(
        $(if ($onPath) { $onPath.Source }),
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
        [IO.Path]::GetFullPath((Join-Path $repo "..\..\sdk\inno-setup\ISCC.exe"))
    )
    $IsccPath = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } |
        Select-Object -First 1
}
if (-not $IsccPath -or -not (Test-Path -LiteralPath $IsccPath)) {
    throw "Inno Setup 6 was not found. Install it or pass -IsccPath <ISCC.exe>."
}

# Run in a child process: the canonical builder uses exit for focused targets.
$shellExe = (Get-Process -Id $PID).Path
$buildArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
    (Join-Path $repo "rebuild-and-launch.ps1"), "-Jobs", "$Jobs",
    "-CudaArchitectures", $CudaArchitectures, "-NoLaunch")
if ($QtDir) { $buildArgs += @("-QtDir", $QtDir) }
if ($NoCuda) { $buildArgs += "-NoCuda" }
& $shellExe @buildArgs
if ($LASTEXITCODE -ne 0) { throw "Canonical application rebuild failed ($LASTEXITCODE)." }

New-Item -ItemType Directory -Force -Path $installerDir | Out-Null
$runtimeDir = Join-Path $installerDir "runtime"
& (Join-Path $repo "packaging\windows\stage-msvc-runtime.ps1") -OutputDir $runtimeDir
Copy-Item -Path (Join-Path $runtimeDir "*.dll") -Destination $deployDir -Force
# The CPU variant is additionally held to "nothing CUDA in the payload and
# nothing CUDA imported": the self-contained audit alone would pass a GPU exe
# whose DLLs were merely dropped, and that exe fails to start on every machine.
$auditArgs = @{ DeployDir = $deployDir }
if ($NoCuda) { $auditArgs.ForbiddenImports = $cudaRuntimeNames }
& (Join-Path $repo "packaging\windows\check-deploy-dependencies.ps1") @auditArgs

# The DPI checker needs the Windows SDK manifest tool on PATH.
$sdkBin = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$sdk = Get-ChildItem -LiteralPath $sdkBin -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName "x64\mt.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $sdk) { throw "Windows SDK mt.exe was not found." }
$savedPath = $env:PATH
try {
    $env:PATH = (Join-Path $sdk.FullName "x64") + ";" + $savedPath
    & (Join-Path $repo "packaging\windows\check-dpi-awareness.ps1") `
        -ExePath (Join-Path $deployDir "ArtemisSDR-NXT.exe")
} finally {
    $env:PATH = $savedPath
}

$cmakeText = Get-Content -LiteralPath (Join-Path $repo "CMakeLists.txt") -Raw
if ($cmakeText -notmatch 'project\(AetherSDR VERSION ([0-9.]+)') {
    throw "Application version was not found in CMakeLists.txt."
}
$version = $Matches[1]
$revision = & git -c "safe.directory=$repo" -C $repo rev-parse --short=8 HEAD
if ($LASTEXITCODE -ne 0) { throw "Could not determine the source revision." }
$fileName = "ArtemisSDR-NXT-v$version-$revision-Windows-x64$variantSuffix-setup"
$isccArgs = @("/DAPP_VERSION=$version", "/DDEPLOY_DIR=$deployDir",
    "/DAPP_SOURCE_EXE=ArtemisSDR-NXT.exe", "/DVC_RUNTIME_DIR=$runtimeDir")
if ($NoCuda) { $isccArgs += "/DNO_CUDA" }   # removes stale cuBLAS on upgrade
& $IsccPath @isccArgs "/O$installerDir" "/F$fileName" (Join-Path $repo "packaging\windows\installer.iss")
if ($LASTEXITCODE -ne 0) { throw "Installer compilation failed ($LASTEXITCODE)." }
$installer = Join-Path $installerDir "$fileName.exe"
# Hash with .NET directly rather than Get-FileHash. In Windows PowerShell 5.1
# Get-FileHash is a function from the Microsoft.PowerShell.Utility script
# module, not a compiled cmdlet, and when powershell.exe is started from a
# cmd.exe that inherited PowerShell 7's PSModulePath (AI-tool sandboxes do
# this) 5.1 finds the 7.x copy of that module first, cannot load it, and the
# function is never defined: "Get-FileHash is not recognized" after a full
# rebuild and a successful Inno Setup compile (seen 2026-11-10).
$sha256 = [System.Security.Cryptography.SHA256]::Create()
$stream = [IO.File]::OpenRead($installer)
try {
    $hash = ([BitConverter]::ToString($sha256.ComputeHash($stream)) -replace '-', '').ToLowerInvariant()
} finally {
    $stream.Dispose()
    $sha256.Dispose()
}
"$hash  $fileName.exe" | Set-Content -LiteralPath "$installer.sha256" -Encoding ascii
# Nothing else is written here: the installer and its .sha256 are the only
# artefacts (operator rule). Symbols stay in build-windows[-cpu]\AetherSDR.pdb,
# not archived and not deployed; see docs/sunsdr/README.md.
Write-Host "Installer: $installer" -ForegroundColor Green
Write-Host "SHA256: $hash"
