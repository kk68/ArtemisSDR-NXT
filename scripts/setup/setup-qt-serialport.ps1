<#
.SYNOPSIS
    Add the Qt SerialPort module to the Qt 6 kit used for the build.

.DESCRIPTION
    Serial PTT/CW keying and other serial-port features need Qt6::SerialPort,
    an add-on module that a source-built or minimal Qt kit may not include.
    This script downloads the official qtserialport source for the kit's exact
    Qt version from download.qt.io, verifies its SHA-256, builds it against
    the kit with qt-configure-module, and installs it into the kit.

    Run inside an MSVC x64 developer environment (rebuild-and-launch.ps1 does
    this). Does nothing if the kit already has Qt6SerialPort.

.PARAMETER QtDir
    Path to the Qt 6 MSVC kit (the folder containing bin\qt-configure-module.bat).

.EXAMPLE
    .\setup-qt-serialport.ps1 -QtDir C:\Qt\6.11.1\msvc2022_64
#>
param(
    [Parameter(Mandatory = $true)][string]$QtDir
)

$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_verify_sha256.ps1"

$config = Join-Path $QtDir "lib\cmake\Qt6SerialPort\Qt6SerialPortConfig.cmake"
if (Test-Path $config) {
    Write-Host "Qt SerialPort already present in $QtDir" -ForegroundColor Green
    exit 0
}

# The module must match the kit's exact Qt version.
$coreConfig = Join-Path $QtDir "lib\cmake\Qt6\Qt6ConfigVersionImpl.cmake"
if (-not (Test-Path $coreConfig)) {
    throw "Not a Qt 6 kit (missing $coreConfig)."
}
$versionLine = Select-String -Path $coreConfig -Pattern 'set\(PACKAGE_VERSION "([0-9.]+)"\)' |
    Select-Object -First 1
if (-not $versionLine) { throw "Could not read the Qt version from $coreConfig." }
$QtVersion = $versionLine.Matches[0].Groups[1].Value
$minor = ($QtVersion -split '\.')[0..1] -join '.'

# SHA-256 of the official source archive, per Qt version (from download.qt.io).
$knownSha256 = @{
    "6.11.1" = "9af31a898ffd9a7e4faf6fed845d29e783c716885789055cbe319f3e072d3974"
}
if (-not $knownSha256.ContainsKey($QtVersion)) {
    throw "No pinned qtserialport checksum for Qt $QtVersion. Add it to setup-qt-serialport.ps1 " +
          "from https://download.qt.io/archive/qt/$minor/$QtVersion/submodules/."
}

$name = "qtserialport-everywhere-src-$QtVersion"
$url = "https://download.qt.io/archive/qt/$minor/$QtVersion/submodules/$name.tar.xz"
$work = Join-Path ([IO.Path]::GetTempPath()) ("qtserialport-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $work | Out-Null
try {
    $archive = Join-Path $work "$name.tar.xz"
    Write-Host "Downloading Qt SerialPort $QtVersion source..." -ForegroundColor Cyan
    Invoke-WebRequest -Uri $url -OutFile $archive
    Confirm-Sha256 -Path $archive -Expected $knownSha256[$QtVersion]

    & "$env:SystemRoot\System32\tar.exe" -xf $archive -C $work
    if ($LASTEXITCODE -ne 0) { throw "Extracting $archive failed." }
    $src = Join-Path $work $name
    $build = Join-Path $work "build"
    New-Item -ItemType Directory -Force -Path $build | Out-Null

    Push-Location $build
    try {
        Write-Host "Configuring Qt SerialPort against $QtDir..." -ForegroundColor Cyan
        & (Join-Path $QtDir "bin\qt-configure-module.bat") $src
        if ($LASTEXITCODE -ne 0) { throw "qt-configure-module failed ($LASTEXITCODE)." }
        Write-Host "Building Qt SerialPort..." -ForegroundColor Cyan
        & cmake --build . --parallel
        if ($LASTEXITCODE -ne 0) { throw "Building Qt SerialPort failed ($LASTEXITCODE)." }
        & cmake --install .
        if ($LASTEXITCODE -ne 0) { throw "Installing Qt SerialPort failed ($LASTEXITCODE)." }
    } finally {
        Pop-Location
    }
} finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}

if (-not (Test-Path $config)) { throw "Qt SerialPort install did not produce $config." }
Write-Host "Qt SerialPort $QtVersion installed into $QtDir" -ForegroundColor Green
