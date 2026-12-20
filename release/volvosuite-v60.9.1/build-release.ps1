param([string]$OutputDirectory, [string]$ZigArchivePath)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$releaseSource = $PSScriptRoot
$source = Join-Path $releaseSource 'source'
$diy = Join-Path $releaseSource 'DIY'
if (-not (Test-Path -LiteralPath (Join-Path $source 'build.ps1') -PathType Leaf) -or
    -not (Test-Path -LiteralPath (Join-Path $source 'tests\run_all.ps1') -PathType Leaf) -or
    -not (Test-Path -LiteralPath (Join-Path $diy 'V200P2Host-source\build.ps1') -PathType Leaf)) {
    throw 'The reviewed Volvo Suite source and DIY helper source must be staged before building.'
}

$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
$powerShell32 = Join-Path $env:WINDIR 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe'
if (-not (Test-Path -LiteralPath $compiler -PathType Leaf) -or
    -not (Test-Path -LiteralPath $powerShell32 -PathType Leaf)) {
    throw 'The required x86 .NET Framework compiler or x86 PowerShell is missing.'
}

$prebuiltWindows = @(Get-ChildItem -LiteralPath $releaseSource -Recurse -File |
    Where-Object { $_.Extension.ToLowerInvariant() -in @('.exe', '.dll', '.pyd', '.sys', '.scr') })
if ($prebuiltWindows.Count -ne 0) {
    throw ('Prebuilt Windows binaries are forbidden in release source: ' +
        (($prebuiltWindows | ForEach-Object FullName) -join ', '))
}

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    if ([string]::IsNullOrWhiteSpace($env:RUNNER_TEMP)) {
        throw 'Pass -OutputDirectory when building outside GitHub Actions.'
    }
    $OutputDirectory = Join-Path $env:RUNNER_TEMP 'volvosuite-v60.9.1-clean-build'
}
$dist = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $dist) {
    throw 'Choose a new, empty release output directory.'
}
New-Item -ItemType Directory -Path $dist | Out-Null

# Snapshot tracked, reviewed source before any compiler writes outputs into it.
$sourceSnapshotRoot = Join-Path $dist 'source-snapshot'
New-Item -ItemType Directory -Path $sourceSnapshotRoot | Out-Null
$snapshot = Join-Path $sourceSnapshotRoot 'VolvoSuite_v60_9_1_Complete_Source'
Copy-Item -LiteralPath $releaseSource -Destination $snapshot -Recurse
$package = Join-Path $dist 'package'
Copy-Item -LiteralPath $snapshot -Destination $package -Recurse
New-Item -ItemType Directory -Force -Path (Join-Path $package 'tools') | Out-Null

& (Join-Path $package 'source\build.ps1') -OutputPath (Join-Path $package 'VolvoSuite.exe')
if ($LASTEXITCODE -ne 0) { throw 'Volvo Suite x86 warnings-as-errors build failed.' }
& (Join-Path $package 'source\monitor\build.ps1') -OutputPath (Join-Path $package 'tools\VolvoP2P3Monitor.exe')
if ($LASTEXITCODE -ne 0) { throw 'Volvo monitor x86 warnings-as-errors build failed.' }

# Pin the helper compiler to the checksum published by ziglang.org/download/index.json.
$zigUri = 'https://ziglang.org/download/0.14.1/zig-x86_64-windows-0.14.1.zip'
$zigSha256 = '554f5378228923ffd558eac35e21af020c73789d87afeabf4bfd16f2e6feed2c'
$zigArchive = Join-Path $dist 'zig-0.14.1.zip'
if ([string]::IsNullOrWhiteSpace($ZigArchivePath)) {
    Invoke-WebRequest -Uri $zigUri -OutFile $zigArchive
} else {
    Copy-Item -LiteralPath $ZigArchivePath -Destination $zigArchive
}
if ((Get-FileHash -LiteralPath $zigArchive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $zigSha256) {
    throw 'Zig compiler archive SHA-256 did not match the pinned official checksum.'
}
New-Item -ItemType Directory -Path (Join-Path $dist 'zig') | Out-Null
& tar.exe -xf $zigArchive -C (Join-Path $dist 'zig')
if ($LASTEXITCODE -ne 0) { throw 'Pinned Zig compiler archive could not be extracted.' }
$zigExe = Join-Path $dist 'zig\zig-x86_64-windows-0.14.1\zig.exe'
if (-not (Test-Path -LiteralPath $zigExe -PathType Leaf)) { throw 'Pinned Zig compiler was not found.' }
$env:PATH = (Split-Path -Parent $zigExe) + [IO.Path]::PathSeparator + $env:PATH
& (Join-Path $package 'DIY\V200P2Host-source\build.ps1') -Test
if ($LASTEXITCODE -ne 0) { throw 'V200 P2 helper build or offline tests failed.' }
Copy-Item -LiteralPath (Join-Path $package 'DIY\V200P2Host-source\bin\V200P2Host.exe') `
    -Destination (Join-Path $package 'tools\V200P2Host.exe')

& (Join-Path $package 'source\tests\run_all.ps1')
if ($LASTEXITCODE -ne 0) { throw 'Windows host tests failed.' }

$smoke = @(
    @{ Name = 'P2ResetSelectionSmoke.ps1'; Assembly = 'VolvoSuite.exe' },
    @{ Name = 'EspP1ProductionUiSmoke.ps1'; Assembly = 'VolvoSuite.exe' },
    @{ Name = 'EspP2ObservedIdentityUiSmoke.ps1'; Assembly = 'VolvoSuite.exe' },
    @{ Name = 'P2RankProfileUiSmoke.ps1'; Assembly = 'tools\VolvoP2P3Monitor.exe' }
)
foreach ($test in $smoke) {
    & $powerShell32 -NoProfile -ExecutionPolicy Bypass `
        -File (Join-Path $package ('source\tests\' + $test.Name)) `
        -AssemblyPath (Join-Path $package $test.Assembly)
    if ($LASTEXITCODE -ne 0) { throw ($test.Name + ' failed.') }
}
$flashTests = @(
    'EspFlashIdleGuardTests.ps1', 'EspFlashPackageAndToolTests.ps1',
    'EspFlashPackageTests.ps1', 'EspFlashReplacePolicyTests.ps1',
    'EspFlashHashCompatibilityTests.ps1'
)
foreach ($name in $flashTests) {
    & $powerShell32 -NoProfile -ExecutionPolicy Bypass `
        -File (Join-Path $package ('source\tests\' + $name))
    if ($LASTEXITCODE -ne 0) { throw ($name + ' failed.') }
}

$report = Join-Path $dist 'self_test_report.txt'
$selfTest = Start-Process -FilePath (Join-Path $package 'VolvoSuite.exe') `
    -ArgumentList ('--self-test "' + $report + '"') -Wait -PassThru -WindowStyle Hidden
if ($selfTest.ExitCode -ne 0 -or
    -not (Test-Path -LiteralPath $report -PathType Leaf) -or
    (Get-Content -LiteralPath $report -Raw).Contains('MISSING')) {
    throw 'VolvoSuite --self-test reported a missing package resource.'
}

$suiteAsset = Join-Path $dist 'VolvoSuite_v60_9_1_20261220.exe'
Copy-Item -LiteralPath (Join-Path $package 'VolvoSuite.exe') -Destination $suiteAsset
$sourceAsset = Join-Path $dist 'VolvoSuite_v60_9_1_Complete_Source_Updated.zip'
Compress-Archive -LiteralPath $snapshot -DestinationPath $sourceAsset -CompressionLevel Optimal
$hashes = Join-Path $dist 'SHA256SUMS.txt'
$entries = @($suiteAsset, $sourceAsset) | ForEach-Object {
    $hash = (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()
    $name = [IO.Path]::GetFileName($_)
    $hash + '  ' + $name
}
[IO.File]::WriteAllText($hashes, (($entries -join "`n") + "`n"), [Text.Encoding]::ASCII)
Write-Output ('Clean release assets: ' + $dist)
Get-Content -LiteralPath $hashes
