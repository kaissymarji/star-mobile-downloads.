$ErrorActionPreference = 'Stop'
$flash = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\EspFlash.ps1')).Path
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    $flash, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw 'EspFlash.ps1 parse failed' }
foreach ($name in @('Get-ByteHash', 'Assert-ReplaceOtherFirmwareBackup')) {
    $policy = $ast.Find({ param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq $name
    }, $true)
    if (-not $policy) { throw "Missing replacement policy: $name" }
    Invoke-Expression $policy.Extent.Text
}

function New-Backup([string]$Project) {
    $flashBytes = New-Object byte[] 0x200000
    $flashBytes[0x10000] = 0xE9
    $magic = [byte[]]@(0x32, 0x54, 0xCD, 0xAB)
    [Array]::Copy($magic, 0, $flashBytes, 0x10020, 4)
    $nameBytes = [Text.Encoding]::ASCII.GetBytes($Project)
    [Array]::Copy($nameBytes, 0, $flashBytes, 0x10050, $nameBytes.Length)
    return ,$flashBytes
}

function Get-PartitionHash([byte[]]$Flash) {
    $part = New-Object byte[] 0xC00
    [Array]::Copy($Flash, 0x8000, $part, 0, $part.Length)
    return Get-ByteHash $part
}

function Assert-Rejected([scriptblock]$Action, [string]$Reason) {
    $rejected = $false
    try { & $Action | Out-Null }
    catch { $rejected = $true }
    if (-not $rejected) { throw "Unsafe replacement accepted: $Reason" }
}

$other = New-Backup 'bitcoin_s3_miner'
$expected = Get-PartitionHash $other
if ((Assert-ReplaceOtherFirmwareBackup $other $expected) -cne
    'bitcoin_s3_miner') {
    throw 'A matching third-party ESP-IDF app was rejected'
}

$volvo = New-Backup 'cem_s3_standalone'
Assert-Rejected { Assert-ReplaceOtherFirmwareBackup $volvo $expected } 'Volvo app'
Assert-Rejected { Assert-ReplaceOtherFirmwareBackup $other ('F' * 64) } 'different partition'
$missingDescriptor = New-Backup 'third_party'
$missingDescriptor[0x10020] = 0
Assert-Rejected { Assert-ReplaceOtherFirmwareBackup $missingDescriptor $expected } 'invalid descriptor'
$truncated = New-Object byte[] 0x100000
Assert-Rejected { Assert-ReplaceOtherFirmwareBackup $truncated $expected } 'short backup'

$text = [IO.File]::ReadAllText($flash)
if ($text -notmatch "ValidateSet\('AppOnly', 'FullFactory', 'ReplaceOtherFirmware'\)" -or
    $text -notmatch 'IsolatedNonVolvoConfirmed' -or
    $text -notmatch 'get-security-info' -or
    $text -notmatch "'0x0', '0x200000'" -or
    $text -notmatch '''0x10000'', \$app') {
    throw 'Replacement mode is missing a required guard, backup, or app-only write'
}
Write-Output 'ESP flash third-party replacement policy passed.'
