<#
.SYNOPSIS
    Check out the Steinberg VST3 SDK submodule for Windows VST hosting.

.DESCRIPTION
    third_party/vst3sdk is a git submodule (MIT, steinbergmedia/vst3sdk) that
    the vendored third_party/aether-vst-bridge compiles against. The SDK keeps
    its actual sources in nested submodules, so a plain `git submodule update
    --init` on the superproject leaves the tree empty and the root CMakeLists
    quietly builds a VST-less AetherSDR.exe whose rack reports "VST hosting is
    not built in this binary".

    This script initialises the submodule and the three nested ones the bridge
    needs (base, pluginterfaces, public.sdk) and skips the rest of the SDK's
    submodules, which carry only samples and tooling. It is idempotent: once
    the tree is populated it exits immediately.

    Requires git and network access on first run.

.EXAMPLE
    .\setup-vst3sdk.ps1
#>

$ErrorActionPreference = "Stop"

$Repo    = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))
$SdkDir  = Join-Path $Repo "third_party\vst3sdk"
$SdkUrl  = "https://github.com/steinbergmedia/vst3sdk"

# The same three files the root CMakeLists gates ENABLE_VST on. Testing the
# directory alone is not enough: an uninitialised submodule is an empty
# directory that already exists.
$Probes = @(
    (Join-Path $SdkDir "pluginterfaces\vst\ivstcomponent.h"),
    (Join-Path $SdkDir "public.sdk\source\vst\hosting\module.cpp"),
    (Join-Path $SdkDir "base\source\fobject.cpp"))

function Test-Vst3Sdk {
    -not ($Probes | Where-Object { -not (Test-Path $_) })
}

# ── Check if already set up ──────────────────────────────────────────────
if (Test-Vst3Sdk) {
    Write-Host "VST3 SDK already set up in $SdkDir" -ForegroundColor Green
    exit 0
}

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    throw ("git was not found, so the VST3 SDK cannot be checked out " +
           "automatically. Install git, or clone $SdkUrl into $SdkDir " +
           "manually (with its base, pluginterfaces and public.sdk " +
           "submodules), then re-run the build.")
}

# ── Superproject submodule ───────────────────────────────────────────────
Write-Host "Checking out the VST3 SDK submodule ($SdkUrl)" -ForegroundColor Cyan
& git -C $Repo submodule update --init third_party/vst3sdk
if ($LASTEXITCODE -ne 0) {
    throw ("Could not check out third_party/vst3sdk (git exit $LASTEXITCODE). " +
           "Check network access to $SdkUrl and re-run the build.")
}

# ── Nested submodules the bridge compiles ────────────────────────────────
Write-Host "Checking out base, pluginterfaces and public.sdk" -ForegroundColor Cyan
& git -C $SdkDir submodule update --init base pluginterfaces public.sdk
if ($LASTEXITCODE -ne 0) {
    throw ("Could not check out the VST3 SDK's nested submodules " +
           "(git exit $LASTEXITCODE). Check network access to $SdkUrl and " +
           "re-run the build.")
}

if (-not (Test-Vst3Sdk)) {
    $missing = $Probes | Where-Object { -not (Test-Path $_) }
    throw ("The VST3 SDK is still incomplete after checkout. Missing: " +
           ($missing -join ", "))
}

Write-Host "VST3 SDK set up in $SdkDir" -ForegroundColor Green
