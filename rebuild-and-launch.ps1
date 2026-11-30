<#
.SYNOPSIS
Incrementally rebuild, deploy, and launch AetherSunSDR on Windows.

.EXAMPLE
.\rebuild-and-launch.ps1

.EXAMPLE
.\rebuild-and-launch.ps1 -QtDir C:\Qt\6.11.1\msvc2022_64 -Jobs 16

.EXAMPLE
.\rebuild-and-launch.ps1 -NoCuda -NoLaunch
Builds the CPU-only variant for machines without an NVIDIA GPU into
build-windows-cpu and deploys it to ..\..\output\ArtemisSDR-NXT-cpu. The
canonical CUDA build tree and deployment are left untouched.
#>
[CmdletBinding()]
param(
    [string]$QtDir = $env:QT_ROOT_DIR,
    [string]$BuildDir,
    [string]$OutputDir,
    [int]$Jobs = 0,
    [ValidatePattern('^[0-9]+[af]?(-real|-virtual)?(;[0-9]+[af]?(-real|-virtual)?)*$')]
    [string]$CudaArchitectures = "75;86;89",
    [string]$Target = "AetherSDR",
    [switch]$NoLaunch,
    # CPU-only ASR: no CUDA fat binaries in the exe, no cuBLAS DLLs in the
    # payload. ggml's CUDA backend is a static import of AetherSDR.exe, so the
    # only way to ship without the 477 MB of cuBLAS is to link without it.
    # Uses its own build and output directories by default so the canonical
    # CUDA build is never reconfigured or overwritten.
    [switch]$NoCuda
)

$ErrorActionPreference = "Stop"
# WSL may pass a truncated PATHEXT/PATH. Normalize before running discovery
# and vcvars, not only after vcvars has already tried to call vswhere/findstr.
$env:PATHEXT = ".COM;.EXE;.BAT;.CMD"
$env:PATH = "$env:SystemRoot\System32;${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;$env:PATH"
$repo = Split-Path -Parent $MyInvocation.MyCommand.Path
$variantSuffix = if ($NoCuda) { "-cpu" } else { "" }
if (-not $BuildDir) { $BuildDir = Join-Path $repo "build-windows$variantSuffix" }
if (-not $OutputDir) {
    $OutputDir = [IO.Path]::GetFullPath(
        (Join-Path $repo "..\..\output\ArtemisSDR-NXT$variantSuffix"))
}
if (-not $QtDir) {
    # WSL interop does not necessarily import Windows user environment
    # variables into the PowerShell process it starts. Read the registry-backed
    # user value explicitly before falling back to the repository SDK path.
    $QtDir = [Environment]::GetEnvironmentVariable("QT_ROOT_DIR", "User")
}
if (-not $QtDir) {
    $candidate = [IO.Path]::GetFullPath(
        (Join-Path $repo "..\..\sdk\qt"))
    if (Test-Path (Join-Path $candidate "bin\windeployqt.exe")) {
        $QtDir = $candidate
    }
}
if (-not $QtDir -or
    -not (Test-Path (Join-Path $QtDir "bin\windeployqt.exe"))) {
    throw "Qt was not found. Set QT_ROOT_DIR or pass -QtDir <Qt msvc2022_64 directory>."
}
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }

function Find-MsvcEnvironment {
    $candidates = @()
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installation = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath
        if ($installation) {
            $candidates += Join-Path $installation "VC\Auxiliary\Build\vcvars64.bat"
        }
    }
    $candidates += @(
        "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )
    $vcvars = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $vcvars) {
        throw "Visual Studio 2022 C++ tools were not found. Install Desktop development with C++."
    }
    return $vcvars
}

$vcvars = Find-MsvcEnvironment
$vcRoot = Split-Path -Parent (
    Split-Path -Parent (Split-Path -Parent $vcvars))
$msvcTools = Get-ChildItem (Join-Path $vcRoot "Tools\MSVC") -Directory |
    Where-Object {
        Test-Path (Join-Path $_.FullName "bin\Hostx64\x64\lib.exe")
    } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1
if (-not $msvcTools) {
    throw "MSVC x64 compiler/library tools were not found below $vcRoot."
}
$msvcBin = Join-Path $msvcTools.FullName "bin\Hostx64\x64"

# 32-bit environment for the VST2 helper (third_party/aether-vst-bridge/
# vst2_x86_host). vcvars32.bat sits next to vcvars64.bat. The toolset is
# pinned to whatever the main build cached in CMakeCache.txt so a machine
# with several MSVC versions installed (14.44 and 14.50 side by side) never
# links the helper with a different compiler than AetherSDR.exe; when there
# is no cache yet, the newest x86-capable toolset below $vcRoot is used.
$vcvars32 = Join-Path (Split-Path -Parent $vcvars) "vcvars32.bat"
$vcvarsVerArg = ""
$msvcBin32 = $null
$msvcTools32 = $null
$mainCache = Join-Path $BuildDir "CMakeCache.txt"
if (Test-Path $mainCache) {
    $cachedCompiler = Select-String -Path $mainCache `
        -Pattern '^CMAKE_CXX_COMPILER:[A-Z]+=(.+)$' | Select-Object -First 1
    if ($cachedCompiler -and
        $cachedCompiler.Matches[0].Groups[1].Value -match 'Tools[\\/]MSVC[\\/]([0-9]+\.[0-9]+\.[0-9]+)[\\/]') {
        $candidate = Join-Path $vcRoot ("Tools\MSVC\" + $Matches[1])
        if (Test-Path (Join-Path $candidate "bin\Hostx64\x86\cl.exe")) {
            $msvcTools32 = Get-Item $candidate
        }
    }
}
if (-not $msvcTools32) {
    $msvcTools32 = Get-ChildItem (Join-Path $vcRoot "Tools\MSVC") -Directory |
        Where-Object { Test-Path (Join-Path $_.FullName "bin\Hostx64\x86\cl.exe") } |
        Sort-Object { [version]$_.Name } -Descending |
        Select-Object -First 1
}
if ($msvcTools32) {
    $msvcBin32 = Join-Path $msvcTools32.FullName "bin\Hostx64\x86"
    $vcvarsVerArg = "-vcvars_ver=" + $msvcTools32.Name
}
$windowsKitsRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
$windowsSdk = Get-ChildItem (Join-Path $windowsKitsRoot "Include") -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName "ucrt\stddef.h") } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1
if (-not $windowsSdk) {
    throw "Windows 10/11 SDK headers were not found. Install a Windows SDK with Visual Studio."
}
$windowsSdkVersion = $windowsSdk.Name
$windowsSdkBin = Join-Path $windowsKitsRoot "bin\$windowsSdkVersion\x64"
if (-not (Test-Path (Join-Path $windowsSdkBin "rc.exe")) -or
    -not (Test-Path (Join-Path $windowsSdkBin "mt.exe"))) {
    throw "Windows SDK resource/manifest tools were not found for $windowsSdkVersion."
}
$cudaBin = $null
$cudaRoot = $env:CUDA_PATH
if (-not $cudaRoot) {
    $cudaRoot = [Environment]::GetEnvironmentVariable("CUDA_PATH", "User")
}
if ($cudaRoot -and (Test-Path (Join-Path $cudaRoot "bin\cudafe++.exe"))) {
    $cudaBin = Join-Path $cudaRoot "bin"
} else {
    $cudaToolkit = Get-ChildItem "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA" `
        -Directory -ErrorAction SilentlyContinue |
        Where-Object { Test-Path (Join-Path $_.FullName "bin\cudafe++.exe") } |
        Sort-Object { [version]($_.Name -replace '^v', '') } -Descending |
        Select-Object -First 1
    if ($cudaToolkit) { $cudaBin = Join-Path $cudaToolkit.FullName "bin" }
}
$cmakeCandidates = @(
    "C:\Program Files\CMake\bin\cmake.exe",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
)
$ninjaCandidates = @(
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe",
    (Join-Path $env:LOCALAPPDATA "Programs\Python\Python310\Scripts\ninja.exe")
)
$cmake = $cmakeCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
$ninja = $ninjaCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $cmake) { throw "CMake was not found. Install CMake or Visual Studio's CMake tools." }
if (-not $ninja) { throw "Ninja was not found. Install Ninja or Visual Studio's CMake tools." }

# -Arch x86 runs the command under vcvars32 instead of vcvars64, pinned with
# -vcvars_ver to the toolset the main build cached (see the helper step below)
# so the 32-bit VST2 helper is compiled by the same MSVC as AetherSDR.exe.
function Invoke-MsvcCommand([string]$Command, [string]$Description,
                            [ValidateSet("x64", "x86")][string]$Arch = "x64") {
    $wrapper = Join-Path ([IO.Path]::GetTempPath()) `
        ("aethersunsdr-" + [Guid]::NewGuid().ToString("N") + ".cmd")
    $vcvarsCall = "call `"$vcvars`" >nul"
    $toolBin = $msvcBin
    $sdkLibArch = "x64"
    if ($Arch -eq "x86") {
        $vcvarsCall = "call `"$vcvars32`" $vcvarsVerArg >nul"
        $toolBin = $msvcBin32
        $sdkLibArch = "x86"
    }
    try {
        @(
            "@echo off",
            $vcvarsCall,
            "if errorlevel 1 exit /b %errorlevel%",
            # vcvars64 invoked by PowerShell-from-WSL can omit the Windows SDK
            # segments even though VS is installed. Add the discovered SDK
            # paths idempotently so standard headers such as stddef.h resolve.
            "set `"INCLUDE=%INCLUDE%;$windowsKitsRoot\Include\$windowsSdkVersion\ucrt;$windowsKitsRoot\Include\$windowsSdkVersion\um;$windowsKitsRoot\Include\$windowsSdkVersion\shared;$windowsKitsRoot\Include\$windowsSdkVersion\winrt;$windowsKitsRoot\Include\$windowsSdkVersion\cppwinrt`"",
            "set `"LIB=%LIB%;$windowsKitsRoot\Lib\$windowsSdkVersion\ucrt\$sdkLibArch;$windowsKitsRoot\Lib\$windowsSdkVersion\um\$sdkLibArch`"",
            # A PowerShell process launched through WSL interop can inherit a
            # translated PATH without System32, and vcvars64 then leaves
            # lib.exe/rc.exe undiscoverable. Pin the already-validated tool
            # directories instead of depending on that inherited PATH shape.
            # NVCC launches cudafe++, ptxas, and nvlink by name. Pin CUDA ahead
            # of the inherited PATH: WSL interop paths can be very long and use
            # forward-slash Windows entries that cmd.exe does not reliably find.
            "set `"PATH=$toolBin;$windowsSdkBin;$cudaBin;$env:SystemRoot\System32;%PATH%`"",
            # Some WSL/IDE launch environments leak a truncated PATHEXT (seen
            # as only .CPL). NVCC invokes cudafe++, ptxas, and nvlink without
            # the .exe suffix, so cmd.exe must have the standard executable
            # extensions regardless of the parent shell's environment.
            "set `"PATHEXT=.COM;.EXE;.BAT;.CMD`"",
            $Command
        ) | Set-Content -Path $wrapper -Encoding Ascii
        # Execute batch files through cmd.exe explicitly. Launching a .cmd file
        # directly through Start-Process can lose the INCLUDE/LIB environment
        # established by vcvars64.bat before Ninja starts cl.exe.
        # Start-Process -PassThru can expose a null ExitCode when PowerShell is
        # itself launched through WSL interop, even after HasExited becomes
        # true. Use Process directly so the native exit status remains
        # available without Start-Process -Wait's descendant-process wait.
        $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
        $startInfo.FileName = $env:ComSpec
        $startInfo.Arguments = "/d /c call `"$wrapper`""
        $startInfo.UseShellExecute = $false
        $process = [System.Diagnostics.Process]::new()
        $process.StartInfo = $startInfo
        if (-not $process.Start()) {
            throw "$Description could not start."
        }
        # The wrapper runs CMake synchronously. Start-Process -Wait also waits
        # for descendant processes such as MSVC's persistent vctip telemetry
        # helper, which can leave a completed build stuck before deployment.
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) {
            throw "$Description failed ($($process.ExitCode))."
        }
    } finally {
        Remove-Item -Force -ErrorAction SilentlyContinue $wrapper
    }
}

# QRZ, SmartLink, and other passwords must survive restarts through Windows
# Credential Manager.  Stage QtKeychain before configure and make its absence a
# hard error so a local distributable cannot silently become session-only.
$keychainConfig = Join-Path $repo "third_party\qtkeychain\lib\cmake\Qt6Keychain\Qt6KeychainConfig.cmake"
$keychainLibrary = Join-Path $repo "third_party\qtkeychain\lib\qt6keychain.lib"
$keychainRuntime = Join-Path $repo "third_party\qtkeychain\bin\qt6keychain.dll"
if (-not (Test-Path $keychainConfig) -or -not (Test-Path $keychainLibrary) -or
    -not (Test-Path $keychainRuntime)) {
    $keychainSetup = Join-Path $repo "scripts\setup\setup-qtkeychain.ps1"
    Invoke-MsvcCommand `
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$keychainSetup`"" `
        "QtKeychain setup"
}

# Serial PTT/CW keying needs the Qt SerialPort add-on module, which a minimal
# or source-built Qt kit may lack. Add it to the kit from Qt's official source
# when missing; configure below sets REQUIRE_SERIALPORT so a kit without it can
# never silently produce a build with serial features switched off.
$serialPortConfig = Join-Path $QtDir "lib\cmake\Qt6SerialPort\Qt6SerialPortConfig.cmake"
if (-not (Test-Path $serialPortConfig)) {
    $serialSetup = Join-Path $repo "scripts\setup\setup-qt-serialport.ps1"
    Invoke-MsvcCommand `
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$serialSetup`" -QtDir `"$QtDir`"" `
        "Qt SerialPort setup"
}

# USB HID devices (LP-500 wattmeter, controllers) link against hidapi. Its
# import library is built by the setup script, not tracked in git, so a clean
# clone must stage it before configure or the link fails on hidapi.lib.
$hidapiLibrary = Join-Path $repo "third_party\hidapi\lib\hidapi.lib"
$hidapiRuntime = Join-Path $repo "third_party\hidapi\bin\hidapi.dll"
if (-not (Test-Path $hidapiLibrary) -or -not (Test-Path $hidapiRuntime)) {
    $hidapiSetup = Join-Path $repo "scripts\setup\setup-hidapi.ps1"
    Invoke-MsvcCommand `
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$hidapiSetup`"" `
        "hidapi setup"
}

# Silero VAD, speaker labeling, and the signal classifier all require ONNX
# Runtime at compile time. Stage the pinned runtime before configure and make
# its absence fatal so the canonical build cannot expose inert ONNX controls.
$onnxHeader = Join-Path $repo "third_party\onnxruntime\include\onnxruntime_cxx_api.h"
$onnxLibrary = Join-Path $repo "third_party\onnxruntime\lib\onnxruntime.lib"
if (-not (Test-Path $onnxHeader) -or -not (Test-Path $onnxLibrary)) {
    $onnxSetup = Join-Path $repo "scripts\setup\setup-onnxruntime.ps1"
    Invoke-MsvcCommand `
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$onnxSetup`"" `
        "ONNX Runtime setup"
}

# VST2/VST3 hosting compiles only against the Steinberg VST3 SDK submodule.
# A plain `git pull` never initialises a newly added submodule, so without this
# step a rebuild after the VST work landed silently produces an AetherSDR.exe
# whose rack reports "VST hosting is not built in this binary". Stage the SDK
# before configure and make its absence fatal (REQUIRE_VST below) so the
# canonical build cannot ship an inert rack.
$vst3Header = Join-Path $repo "third_party\vst3sdk\pluginterfaces\vst\ivstcomponent.h"
$vst3Module = Join-Path $repo "third_party\vst3sdk\public.sdk\source\vst\hosting\module.cpp"
$vst3Base = Join-Path $repo "third_party\vst3sdk\base\source\fobject.cpp"
if (-not (Test-Path $vst3Header) -or -not (Test-Path $vst3Module) -or
    -not (Test-Path $vst3Base)) {
    $vst3Setup = Join-Path $repo "scripts\setup\setup-vst3sdk.ps1"
    Invoke-MsvcCommand `
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$vst3Setup`"" `
        "VST3 SDK setup"
}

Write-Host "Configuring $BuildDir$(if ($NoCuda) { ' (CPU-only ASR, no CUDA)' })" -ForegroundColor Cyan
# Both GPU backends are forced off explicitly in the CPU variant so the result
# does not depend on which SDKs happen to be installed on the build machine:
# with CUDA merely absent, CMake would try Vulkan next.
$asrGpuFlags = if ($NoCuda) {
    "-DENABLE_ASR_CUDA=OFF -DENABLE_ASR_VULKAN=OFF "
} else {
    $flags = "-DCMAKE_CUDA_ARCHITECTURES=`"$CudaArchitectures`" "
    # NVCC only accepts host compilers it knows: CUDA 13.1 rejects the
    # VS 18 (MSVC 14.50) cl.exe that vcvars selects, CMake's CUDA probe then
    # caches "not found", and the build silently drops to CPU-only ASR.
    # Point NVCC at the newest VS 2022 (MSVC 14.4x) cl.exe when one is
    # installed; the C++ code is still compiled by the vcvars toolset.
    $nvcc = if ($cudaBin) { Join-Path $cudaBin "nvcc.exe" } else { $null }
    if ($nvcc -and (Test-Path $nvcc)) {
        $cudaHostCl = Get-ChildItem "C:\Program Files*\Microsoft Visual Studio\2022\*\VC\Tools\MSVC\14.4*\bin\Hostx64\x64\cl.exe" `
            -ErrorAction SilentlyContinue |
            Sort-Object { [version]$_.Directory.Parent.Parent.Parent.Name } -Descending |
            Select-Object -First 1
        $flags += "-DCMAKE_CUDA_COMPILER=`"$($nvcc -replace '\\', '/')`" "
        if ($cudaHostCl) {
            $flags += "-DCMAKE_CUDA_HOST_COMPILER=`"$($cudaHostCl.FullName -replace '\\', '/')`" "
        } else {
            Write-Warning ("No VS 2022 (MSVC 14.4x) compiler found for NVCC; if CMake reports " +
                "'unsupported Microsoft Visual Studio version', install the VS 2022 C++ build tools.")
        }
    } else {
        Write-Warning "CUDA toolkit not found; ASR will build without the CUDA GPU backend."
    }
    $flags
}
$configure = "`"$cmake`" -S `"$repo`" -B `"$BuildDir`" -G Ninja " +
    "-DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=`"$QtDir`" " +
    "-DCMAKE_MAKE_PROGRAM=`"$ninja`" " +
    "-DREQUIRE_KEYCHAIN=ON -DREQUIRE_ASR_ONNX=ON -DREQUIRE_VST=ON -DREQUIRE_SERIALPORT=ON " +
    $asrGpuFlags +
    "-DAETHER_GPU_SPECTRUM=ON -DAETHER_EMBED_DFNR_MODEL=ON"
Invoke-MsvcCommand $configure "CMake configure"

Write-Host "Building $Target" -ForegroundColor Cyan
# Bounded retry. On the build machine cl.exe dies at random with C1001
# (i9-14900K corrected machine checks on the launch BIOS microcode), and a
# full rebuild of ~650 translation units, which is what the installer forces,
# hits it more often than not. `-k 0` keeps ninja compiling past a crashed
# translation unit instead of stopping at the first failure: measured at
# about one crash per 50 files on the CPU-variant rebuild (2026-11-10), a
# stop-on-first-failure attempt got through ~25 files, so three attempts
# could never finish and rebuild-installer-cpu.ps1 failed every time. With
# -k 0 one attempt compiles everything that compiles, and each retry only
# redoes the handful that crashed. A genuine compile error still fails on
# every attempt (the retries take seconds, since only that file is rebuilt)
# and the script still stops; only a transient crash gets past.
$build = "`"$cmake`" --build `"$BuildDir`" --config Release " +
    "--target $Target -j $Jobs -- -k 0"
$buildAttempts = 5
for ($attempt = 1; $attempt -le $buildAttempts; $attempt++) {
    try {
        Invoke-MsvcCommand $build "Build"
        break
    } catch {
        if ($attempt -ge $buildAttempts) { throw }
        Write-Host "Build attempt $attempt failed ($($_.Exception.Message)); retrying (ninja resumes at the failed step)." -ForegroundColor Yellow
    }
}

if ($Target -ne "AetherSDR") {
    Write-Host "$Target built successfully" -ForegroundColor Green
    exit 0
}

# 32-bit VST2 helper. The x64 app cannot LoadLibrary a 32-bit plug-in, so
# the vendored bridge spawns artemis-vst2-x86-host.exe per x86 VST2 entry
# and looks for it next to the executable that contains the bridge
# (AetherSDR.exe, aether-vst-smoke.exe). It is a separate 32-bit CMake tree
# under vcvars32 - the root CMake cannot build it - with a static CRT, so it
# ships as one self-contained exe. Missing vcvars32 only costs 32-bit VST2
# support: warn and carry on.
$vst2HostSource = Join-Path $repo "third_party\aether-vst-bridge\vst2_x86_host"
$vst2HostExe = "artemis-vst2-x86-host.exe"
if (Test-Path (Join-Path $vst2HostSource "CMakeLists.txt")) {
    if (-not (Test-Path $vcvars32) -or -not $msvcBin32) {
        Write-Warning ("vcvars32.bat or an x86 MSVC toolset was not found next to $vcvars; " +
            "skipping $vst2HostExe (32-bit VST2 plug-ins will report 'File not found').")
    } else {
        $vst2HostBuildDir = Join-Path $repo "build-windows-vst2-x86"
        Write-Host "Configuring $vst2HostBuildDir (32-bit, $($msvcTools32.Name))" -ForegroundColor Cyan
        $vst2Configure = "`"$cmake`" -S `"$vst2HostSource`" -B `"$vst2HostBuildDir`" -G Ninja " +
            "-DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=`"$ninja`""
        Invoke-MsvcCommand $vst2Configure "VST2 x86 helper configure" -Arch x86
        Write-Host "Building $vst2HostExe" -ForegroundColor Cyan
        $vst2Build = "`"$cmake`" --build `"$vst2HostBuildDir`" --config Release -j $Jobs"
        Invoke-MsvcCommand $vst2Build "VST2 x86 helper build" -Arch x86
        $vst2Built = Join-Path $vst2HostBuildDir $vst2HostExe
        if (-not (Test-Path $vst2Built)) {
            throw "$vst2HostExe was not produced in $vst2HostBuildDir."
        }
        # Next to AetherSDR.exe / aether-vst-smoke.exe in the build tree; the
        # payload copy loop below carries it into $OutputDir.
        Copy-Item -Force $vst2Built $BuildDir
    }
}

# Stop-Process requests termination but can return before Windows releases the
# executable mapping. Wait on each process before replacing deployed binaries.
# Only instances running from this deployment are stopped: a CPU-variant
# build must not take down the radio running from the canonical deployment.
$outputPrefix = [IO.Path]::GetFullPath($OutputDir).TrimEnd('\') + '\'
$deploymentProcesses = @(Get-Process AetherSDR, AeatherSunSDR, ArtemisSDR-NXT, artemis-vst2-x86-host -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith($outputPrefix, [StringComparison]::OrdinalIgnoreCase) })
foreach ($deploymentProcess in $deploymentProcesses) {
    Stop-Process -InputObject $deploymentProcess -Force
    if (-not $deploymentProcess.WaitForExit(10000)) {
        throw "Timed out waiting for $($deploymentProcess.ProcessName) to exit before deployment."
    }
}
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

$builtExe = Join-Path $BuildDir "AetherSDR.exe"
$deployedExe = Join-Path $OutputDir "ArtemisSDR-NXT.exe"
Copy-Item -Force $builtExe $deployedExe

$canarySource = Join-Path $PSScriptRoot "tools\canary"
$canaryOutput = Join-Path $OutputDir "canary"
New-Item -ItemType Directory -Force -Path $canaryOutput | Out-Null
Copy-Item -Force (Join-Path $canarySource "canary_server.py") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "nemotron_server.py") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "ham_context.py") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "setup_canary.sh") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "setup_nemotron.sh") $canaryOutput
# Send Assist speech service (Qwen3-TTS + Chatterbox workers in WSL).
Copy-Item -Force (Join-Path $canarySource "tts_server.py") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "tts_engine_worker.py") $canaryOutput
Copy-Item -Force (Join-Path $canarySource "setup_tts.sh") $canaryOutput
foreach ($dll in @("deepfilter.dll", "hidapi.dll", "libfftw3-3.dll", "libfftw3f-3.dll",
                   "onnxruntime.dll", "onnxruntime_providers_shared.dll", "portaudio.dll",
                   $vst2HostExe)) {   # 32-bit VST2 helper, static CRT (see above)
    $source = Join-Path $BuildDir $dll
    if (Test-Path $source) { Copy-Item -Force $source $OutputDir }
}

# ggml's CUDA backend links cuBLAS dynamically.  Keep the deployed application
# self-contained instead of relying on the developer machine's CUDA PATH.
$cudaRuntimePatterns = @("cublas64_*.dll", "cublasLt64_*.dll")
if ($NoCuda) {
    # The CPU variant must not carry them, even into a reused output directory.
    foreach ($pattern in $cudaRuntimePatterns) {
        Get-ChildItem -Path $OutputDir -Filter $pattern -File -ErrorAction SilentlyContinue |
            ForEach-Object { Remove-Item -Force $_.FullName }
    }
} elseif ($cudaBin -and (Test-Path $cudaBin)) {
    foreach ($pattern in $cudaRuntimePatterns) {
        Get-ChildItem -Path $cudaBin -Filter $pattern -File -Recurse -ErrorAction SilentlyContinue |
            ForEach-Object { Copy-Item -Force $_.FullName $OutputDir }
    }
}

# windeployqt resolves QtKeychain as a Qt module and expects its DLL in the Qt
# kit's bin directory while scanning dependencies. Stage it there for the scan
# and explicitly include it in the output payload.
$keychainDll = Join-Path $repo "third_party\qtkeychain\bin\qt6keychain.dll"
if (Test-Path $keychainDll) {
    Copy-Item -Force $keychainDll (Join-Path $QtDir "bin")
    Copy-Item -Force $keychainDll $OutputDir
}

# This is idempotent and ensures a fresh clone receives all required Qt plugins
# and runtime libraries in the same canonical output directory.
$deployProcess = Start-Process `
    -FilePath (Join-Path $QtDir "bin\windeployqt.exe") `
    -ArgumentList @("--release", "--no-translations", $deployedExe) `
    -NoNewWindow -Wait -PassThru
if ($deployProcess.ExitCode -ne 0) {
    throw "windeployqt failed ($($deployProcess.ExitCode))."
}

if (-not $NoLaunch) {
    $process = Start-Process -FilePath $deployedExe `
        -WorkingDirectory $OutputDir -PassThru
    Write-Host "AetherSunSDR launched (PID $($process.Id))" -ForegroundColor Green
} else {
    Write-Host "ArtemisSDR-NXT rebuilt and deployed to $deployedExe" -ForegroundColor Green
}
