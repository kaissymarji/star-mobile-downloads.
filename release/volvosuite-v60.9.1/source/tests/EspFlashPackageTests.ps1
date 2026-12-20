$ErrorActionPreference = 'Stop'
if ([IntPtr]::Size -ne 4) {
    $powerShell32 = Join-Path $env:WINDIR 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe'
    if (-not (Test-Path -LiteralPath $powerShell32 -PathType Leaf)) {
        throw '32-bit PowerShell is required to inspect the x86 VolvoSuite executable.'
    }
    & $powerShell32 -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath
    if ($LASTEXITCODE -ne 0) { throw 'x86 ESP flash package test failed.' }
    return
}
$sourceRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$packageRoot = (Resolve-Path -LiteralPath (Join-Path $sourceRoot '..')).Path
$exe = Join-Path $packageRoot 'VolvoSuite.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf) -and
    (Test-Path -LiteralPath (Join-Path $sourceRoot 'VolvoSuite.exe') -PathType Leaf)) {
    $packageRoot = $sourceRoot
    $exe = Join-Path $packageRoot 'VolvoSuite.exe'
}
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    throw 'Build VolvoSuite.exe before running this test.'
}
$assembly = [Reflection.Assembly]::LoadFrom($exe)
$dialog = $assembly.GetType('EspFlashDialog', $true)
$flags = [Reflection.BindingFlags]'Static,NonPublic'
$verify = $dialog.GetMethod('TryVerifyFirmwarePackageRoot', $flags)
$validArgs = @($packageRoot, '')
if (-not [bool]$verify.Invoke($null, $validArgs)) {
    throw "The packaged v60.1 firmware was rejected: $($validArgs[1])"
}
$invalidArgs = @($env:TEMP, '')
if ([bool]$verify.Invoke($null, $invalidArgs)) {
    throw 'A folder without verified firmware was accepted.'
}
$extract = $dialog.GetMethod('ExtractFlashScript', $flags)
$script = [string]$extract.Invoke($null, @())
$expected = if ($packageRoot -eq $sourceRoot) {
    Join-Path $sourceRoot 'EspFlash.ps1'
} else {
    Join-Path $packageRoot 'source\EspFlash.ps1'
}
if ((Get-FileHash -LiteralPath $script -Algorithm SHA256).Hash -ne
    (Get-FileHash -LiteralPath $expected -Algorithm SHA256).Hash) {
    throw 'The embedded script differs from the build input.'
}
Remove-Item -LiteralPath $script -Force
Remove-Item -LiteralPath (Split-Path -Parent $script) -Force

$cacheParent = Join-Path $env:TEMP ('VolvoSuiteFirmwareTest-' + [Guid]::NewGuid().ToString('N'))
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
$resolvedCache = [IO.Path]::GetFullPath($cacheParent)
if (-not $resolvedCache.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Firmware test cache escaped the temporary directory.'
}
function Invoke-OneStringMethod([Reflection.MethodInfo]$method, [string]$value) {
    $methodArgs = New-Object 'object[]' 1
    $methodArgs[0] = [string]$value
    return $method.Invoke($null, $methodArgs)
}
try {
    $embedded = $dialog.GetMethod('ExtractEmbeddedFirmwarePackage', $flags)
    $first = [string](Invoke-OneStringMethod $embedded $cacheParent)
    $firstArgs = @($first, '')
    if (-not [bool]$verify.Invoke($null, $firstArgs)) {
        throw "The extracted embedded firmware was rejected: $($firstArgs[1])"
    }
    if ($first -ne [string](Invoke-OneStringMethod $embedded $cacheParent)) {
        throw 'A second extraction did not reuse the verified cache.'
    }
    $firstApp = Join-Path $first 'DIY\firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
    $sourceApp = Join-Path $packageRoot 'DIY\firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
    if ((Get-FileHash -LiteralPath $firstApp -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $sourceApp -Algorithm SHA256).Hash) {
        throw 'The extracted embedded app differs from the verified build input.'
    }
    $sourceBoot = Join-Path $packageRoot 'DIY\firmware\bootloader.bin'
    $sourcePartition = Join-Path $packageRoot 'DIY\firmware\partition-table.bin'
    $sourceManifest = Join-Path $packageRoot 'DIY\SHA256SUMS.txt'
    foreach ($pair in @(@('DIY\firmware\bootloader.bin', $sourceBoot),
                        @('DIY\firmware\partition-table.bin', $sourcePartition),
                        @('DIY\SHA256SUMS.txt', $sourceManifest))) {
        if ((Get-FileHash -LiteralPath (Join-Path $first $pair[0]) -Algorithm SHA256).Hash -ne
            (Get-FileHash -LiteralPath $pair[1] -Algorithm SHA256).Hash) {
            throw "The extracted embedded resource differs: $($pair[0])"
        }
    }
    [IO.File]::WriteAllBytes($firstApp, [byte[]]@(0))
    $repair = [string](Invoke-OneStringMethod $embedded $cacheParent)
    if ($repair -eq $first -or -not [bool]$verify.Invoke($null, @($repair, ''))) {
        throw 'A corrupt firmware cache was not repaired safely.'
    }
    if ((Get-Item -LiteralPath $firstApp).Length -ne 1) {
        throw 'The corrupt cache was overwritten during repair.'
    }
    if ($repair -ne [string](Invoke-OneStringMethod $embedded $cacheParent)) {
        throw 'A subsequent lookup did not reuse the verified repair.'
    }
    $blockedCacheParent = Join-Path $cacheParent 'blocked-cache-parent'
    [IO.File]::WriteAllText($blockedCacheParent, 'not a directory')
    $lookup = $dialog.GetMethod('FindFirmwarePackageRootFromCandidates', $flags)
    $lookupArgs = New-Object 'object[]' 2
    $lookupArgs[0] = [string]$blockedCacheParent
    $lookupArgs[1] = [string[]]@($packageRoot)
    $fallback = [string]$lookup.Invoke($null, $lookupArgs)
    if ($fallback -ne $packageRoot) {
        throw 'The verified external package was not used when embedded extraction failed.'
    }
} finally {
    if (Test-Path -LiteralPath $resolvedCache) {
        Remove-Item -LiteralPath $resolvedCache -Recurse -Force
    }
}
Write-Output 'ESP flash package, embedded extraction, hash, repair and fallback tests passed.'
