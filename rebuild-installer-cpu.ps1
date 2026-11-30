<#
.SYNOPSIS
Build and package the CPU-only Windows installer, for testers without an NVIDIA GPU.
.DESCRIPTION
Thin entry point for `rebuild-installer.ps1 -NoCuda`. The canonical build
links ggml's CUDA backend into AetherSDR.exe, which makes cublas64_13.dll a
static import: the two cuBLAS DLLs are 477 MB of the 767 MB payload and the
exe carries another 113 MB of CUDA fat binaries. Leaving the DLLs out of the
installer would therefore break start-up on every machine. This variant is
instead linked without the CUDA (and Vulkan) ASR backends, so Copy Assist
runs whisper on the CPU and nothing NVIDIA ships.

It builds in build-windows-cpu, deploys to ..\..\output\ArtemisSDR-NXT-cpu,
refuses to package an exe that still imports CUDA, and writes
ArtemisSDR-NXT-v<version>-<hash>-Windows-x64-cpu-setup.exe (+ .sha256) to
..\..\output\installers. The canonical CUDA build tree, deployment and
installer are never touched; keep using rebuild-and-launch.ps1 and
rebuild-installer.ps1 for those.
.EXAMPLE
.\rebuild-installer-cpu.ps1 -Jobs 12
#>
[CmdletBinding()]
param(
    [string]$QtDir = $env:QT_ROOT_DIR,
    [int]$Jobs = 0,
    [string]$IsccPath
)

$ErrorActionPreference = "Stop"
$forward = @{ Jobs = $Jobs; NoCuda = $true }
if ($QtDir) { $forward.QtDir = $QtDir }
if ($IsccPath) { $forward.IsccPath = $IsccPath }
& (Join-Path $PSScriptRoot "rebuild-installer.ps1") @forward
