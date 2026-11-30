<# Rebuild the independently deployed Linux bridge, not the Qt application. #>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$output = [IO.Path]::GetFullPath((Join-Path $repo '../../output/sunsdr-bridge'))
$cache = Join-Path $output 'artemis-source'
$source = Join-Path $output 'source'
$publish = Join-Path $output 'linux-x64'
$revision = '22f321619a8207de1c0c80a226355910bb8f9159'
$url = 'https://github.com/kk68/ArtemisSDR-Next.git'
New-Item -ItemType Directory -Force $source | Out-Null
if (-not (Test-Path (Join-Path $cache '.git'))) {
    & git clone --filter=blob:none --no-checkout $url $cache
    if ($LASTEXITCODE -ne 0) { throw 'Artemis source clone failed' }
}
# Read immutable original source; never build from an operator's working tree.
foreach ($file in @('Program.cs', 'Artemis.SunSDR.Bridge.csproj', 'README.md')) {
    $lines = & git -C $cache show "${revision}:tools/Artemis.SunSDR.Bridge/$file"
    if ($LASTEXITCODE -ne 0) { throw "Cannot read pinned $file" }
    [IO.File]::WriteAllText((Join-Path $source $file), ($lines -join "`n") + "`n")
}
$license = & git -C $cache show "${revision}:LICENSE"
if ($LASTEXITCODE -ne 0) { throw 'Cannot read upstream license' }
[IO.File]::WriteAllText((Join-Path $source 'LICENSE'), ($license -join "`n") + "`n")
$program = Join-Path $source 'Program.cs'
$original = [IO.File]::ReadAllText($program)
$old = 'if (ClientTxRecentlyActive())'
if ([regex]::Matches($original, [regex]::Escape($old)).Count -ne 1) {
    throw 'Pinned bridge receive filter did not match exactly once'
}
[IO.File]::WriteAllText($program, $original.Replace($old,
    'if (!RadioStreamPolicy.ShouldForward(packet, ClientTxRecentlyActive()))'))
$policy = Join-Path $repo 'src/core/backends/sunsdr/bridge/RadioStreamPolicy.cs'
Copy-Item -LiteralPath $policy -Destination $source -Force
$policyHash = (Get-FileHash -LiteralPath $policy -Algorithm SHA256).Hash.ToLowerInvariant()
& dotnet run --project (Join-Path $repo 'tests/sunsdr_bridge/TelemetryPolicyTest.csproj') `
    --configuration Release --artifacts-path (Join-Path $output 'test-artifacts')
if ($LASTEXITCODE -ne 0) { throw 'Offline telemetry policy tests failed' }
& dotnet publish (Join-Path $source 'Artemis.SunSDR.Bridge.csproj') `
    --configuration Release --runtime linux-x64 --self-contained true `
    -p:PublishSingleFile=true "-p:InformationalVersion=1.0.0+telemetry.$($policyHash.Substring(0,12))" `
    --output $publish
if ($LASTEXITCODE -ne 0) { throw 'Linux bridge publish failed' }
Copy-Item -LiteralPath (Join-Path $source 'LICENSE') -Destination $publish -Force
$binary = Join-Path $publish 'Artemis.SunSDR.Bridge'
$binaryHash = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText((Join-Path $publish 'build-provenance.txt'),
    "Artemis source: $url $revision`nPolicy SHA256: $policyHash`nBinary SHA256: $binaryHash`n")
Write-Host "Built $binary (SHA256 $binaryHash)"
