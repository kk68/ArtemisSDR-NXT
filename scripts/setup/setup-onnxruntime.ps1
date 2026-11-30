<#
.SYNOPSIS
    Download ONNX Runtime prebuilt binaries for Windows x64.

.DESCRIPTION
    Downloads the official ONNX Runtime 1.18.x prebuilt release from GitHub
    and places headers / import library / DLL in third_party/onnxruntime/
    ready for CMake (find_library / find_path).

    Required only for the S_History_v2-AI CNN signal classifier.
    AetherSDR compiles and runs without it — ONNX is an optional enhancement.

.EXAMPLE
    .\setup-onnxruntime.ps1
#>

$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_verify_sha256.ps1"

# Pinned to the ONNX Runtime that sherpa-onnx bundles so a build with both shares
# one runtime (no symbol-version clash). Keep in sync with setup-onnxruntime.sh.
$OrtVersion = "1.27.0"
$OrtUrl     = "https://github.com/microsoft/onnxruntime/releases/download/v${OrtVersion}/onnxruntime-win-x64-${OrtVersion}.zip"
# SHA256 of the release zip. Bump alongside the version.
$OrtSha256  = "c5c81710938e68079ff1a192b04897faabe4b43830d48f39f27ecd4e16138bfc"
# Fallback: Microsoft's official NuGet package of the same release (same
# binaries). Used when the GitHub release download is unavailable.
$OrtNugetUrl    = "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${OrtVersion}/microsoft.ml.onnxruntime.${OrtVersion}.nupkg"
$OrtNugetSha256 = "c725e8cefdfe4de08befb9f79b3f218c162439cdcdb97cbbb5192888d58ea669"
$OutDir     = "third_party\onnxruntime"
$ZipFile    = "third_party\onnxruntime-win-x64-${OrtVersion}.zip"
$NupkgFile  = "third_party\microsoft.ml.onnxruntime.${OrtVersion}.nupkg"

# ── Check if already set up ──────────────────────────────────────────────
if (Test-Path "$OutDir\lib\onnxruntime.lib") {
    Write-Host "ONNX Runtime already set up in $OutDir" -ForegroundColor Green
    exit 0
}

# ── Create directories ───────────────────────────────────────────────────
New-Item -ItemType Directory -Force -Path "third_party" | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path "$OutDir\include" | Out-Null
New-Item -ItemType Directory -Force -Path "$OutDir\lib" | Out-Null
New-Item -ItemType Directory -Force -Path "$OutDir\bin" | Out-Null

# ── Download ─────────────────────────────────────────────────────────────
if (-not (Test-Path $ZipFile)) {
    Write-Host "Downloading ONNX Runtime ${OrtVersion} prebuilt package..." -ForegroundColor Cyan
    $githubOk = $true
    try {
        Invoke-WebRequest -Uri $OrtUrl -OutFile $ZipFile
    } catch {
        $githubOk = $false
        if (Test-Path $ZipFile) { Remove-Item -Force $ZipFile }
        Write-Host "  GitHub release unavailable ($($_.Exception.Message)); using the NuGet package." -ForegroundColor Yellow
    }
    if ($githubOk) {
        Confirm-Sha256 -Path $ZipFile -Expected $OrtSha256
    } else {
        # ── NuGet fallback: same release, different container layout ─────
        Invoke-WebRequest -Uri $OrtNugetUrl -OutFile $NupkgFile
        Confirm-Sha256 -Path $NupkgFile -Expected $OrtNugetSha256
        $nugetDir = "third_party\onnxruntime-nuget-temp"
        if (Test-Path $nugetDir) { Remove-Item -Recurse -Force $nugetDir }
        Expand-Archive -Path $NupkgFile -DestinationPath $nugetDir -Force
        Copy-Item "$nugetDir\build\native\include\*" "$OutDir\include\" -Recurse -Force
        Copy-Item "$nugetDir\runtimes\win-x64\native\onnxruntime.lib" "$OutDir\lib\onnxruntime.lib"
        Get-ChildItem "$nugetDir\runtimes\win-x64\native" -Filter "*.dll" |
            ForEach-Object { Copy-Item $_.FullName "$OutDir\bin\$($_.Name)" }
        foreach ($notice in @("LICENSE", "ThirdPartyNotices.txt")) {
            if (Test-Path "$nugetDir\$notice") { Copy-Item "$nugetDir\$notice" "$OutDir\" }
        }
        Remove-Item -Recurse -Force $nugetDir
        Remove-Item -Force $NupkgFile
        Write-Host "ONNX Runtime ${OrtVersion} ready in $OutDir (from NuGet)" -ForegroundColor Green
        exit 0
    }
}

# ── Extract ──────────────────────────────────────────────────────────────
Write-Host "Extracting..." -ForegroundColor Cyan
$tempDir = "third_party\onnxruntime-temp"
if (Test-Path $tempDir) { Remove-Item -Recurse -Force $tempDir }
Expand-Archive -Path $ZipFile -DestinationPath $tempDir -Force

$srcDir = Get-ChildItem "$tempDir\onnxruntime-win-x64-*" -Directory | Select-Object -First 1
if (-not $srcDir) {
    Write-Error "Could not find extracted onnxruntime directory in $tempDir"
    exit 1
}

# ── Copy headers ─────────────────────────────────────────────────────────
# ONNX Runtime packages keep headers directly in include/
Copy-Item "$($srcDir.FullName)\include\*" "$OutDir\include\" -Recurse -Force

# ── Copy lib / DLL ───────────────────────────────────────────────────────
# The prebuilt package puts .lib and .dll together in lib/
$libFile = Get-ChildItem "$($srcDir.FullName)\lib" -Filter "onnxruntime.lib" | Select-Object -First 1
$dllFiles = Get-ChildItem "$($srcDir.FullName)\lib" -Filter "*.dll"

if (-not $libFile) {
    Write-Error "onnxruntime.lib not found in extracted package"
    exit 1
}

Copy-Item $libFile.FullName "$OutDir\lib\onnxruntime.lib"
foreach ($dll in $dllFiles) {
    Copy-Item $dll.FullName "$OutDir\bin\$($dll.Name)"
}

# ── Cleanup ──────────────────────────────────────────────────────────────
Remove-Item -Recurse -Force $tempDir
Remove-Item -Force $ZipFile

Write-Host "ONNX Runtime ${OrtVersion} ready in $OutDir" -ForegroundColor Green
Write-Host "  Headers: $OutDir\include\"
Write-Host "  Lib:     $OutDir\lib\onnxruntime.lib"
Write-Host "  DLLs:    $OutDir\bin\"
Write-Host ""
Write-Host "Re-run CMake to pick up ONNX Runtime:" -ForegroundColor Yellow
Write-Host "  cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo"
