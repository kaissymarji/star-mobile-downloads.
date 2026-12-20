$ErrorActionPreference = 'Stop'
$sourceRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$flash = Join-Path $sourceRoot 'EspFlash.ps1'
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    $flash, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw 'EspFlash.ps1 parse failed.' }
$legacyHashCalls = @($ast.FindAll({ param($node)
    $node -is [System.Management.Automation.Language.CommandAst] -and
    $node.GetCommandName() -eq 'Get-FileHash'
}, $true))
if ($legacyHashCalls.Count) {
    throw 'The runtime flasher still depends on Get-FileHash.'
}
foreach ($name in @('Get-FileSha256', 'Assert-Hash')) {
    $definition = $ast.Find({ param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq $name
    }, $true)
    if (-not $definition) { throw "Missing runtime hash helper: $name" }
    Invoke-Expression $definition.Extent.Text
}
function Get-FileHash { throw 'Get-FileHash is intentionally unavailable in this test.' }
$known = 'BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD'
$temp = Join-Path $env:TEMP ('VolvoSuiteHashTest-' + [Guid]::NewGuid().ToString('N'))
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
$resolvedTemp = [IO.Path]::GetFullPath($temp)
if (-not $resolvedTemp.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Hash test directory escaped the temporary directory.'
}
try {
    [IO.Directory]::CreateDirectory($temp) | Out-Null
    $sample = Join-Path $temp 'sample.bin'
    [IO.File]::WriteAllBytes($sample, [Text.Encoding]::ASCII.GetBytes('abc'))
    if ((Get-FileSha256 $sample) -cne $known) {
        throw 'The .NET file SHA-256 differs from the known abc vector.'
    }
    Assert-Hash $sample $known
    [IO.File]::WriteAllBytes($sample, [Text.Encoding]::ASCII.GetBytes('abd'))
    $rejected = $false
    try { Assert-Hash $sample $known } catch { $rejected = $true }
    if (-not $rejected) { throw 'A modified file passed SHA-256 validation.' }
    $rejected = $false
    try { Assert-Hash (Join-Path $temp 'missing.bin') $known }
    catch { $rejected = $true }
    if (-not $rejected) { throw 'A missing file passed SHA-256 validation.' }

    $packageRoot = if (Test-Path -LiteralPath (Join-Path $sourceRoot 'DIY\SHA256SUMS.txt')) {
        $sourceRoot
    } else {
        (Resolve-Path -LiteralPath (Join-Path $sourceRoot '..')).Path
    }
    $powerShell = Join-Path $PSHOME 'powershell.exe'
    & $powerShell -NoProfile -ExecutionPolicy Bypass -File $flash -Port COM1 `
        -Mode FullFactory -FirmwareRoot $packageRoot -VerifyPackageOnly | Out-Null
    if ($LASTEXITCODE -ne 0) {
        throw 'The read-only verified-package check failed with the .NET hash helper.'
    }
} finally {
    if (Test-Path -LiteralPath $resolvedTemp) {
        Remove-Item -LiteralPath $resolvedTemp -Recurse -Force
    }
}
Write-Output 'ESP flash .NET SHA-256 compatibility and package verification passed.'
