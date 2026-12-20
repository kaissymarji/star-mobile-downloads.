param([string]$AssemblyPath)
$ErrorActionPreference = 'Stop'
$defaultAssembly = Join-Path $PSScriptRoot '..\VolvoSuite_Commercial_Candidate.exe'
if (-not $AssemblyPath) { $AssemblyPath = $defaultAssembly }
$assembly = [System.Reflection.Assembly]::LoadFile(
    (Resolve-Path -LiteralPath $AssemblyPath).Path)
$formType = $assembly.GetType('VolvoSuiteForm', $true)
$sessionType = $assembly.GetType('ModuleSessionPaths', $true)
$flags = [System.Reflection.BindingFlags]'NonPublic,Static'
$select = $formType.GetMethod('SelectP2CemType', $flags)
$newToken = $sessionType.GetMethod('NewAutomaticP2ModuleToken', $flags)
if ($null -eq $select -or $null -eq $newToken) {
    throw 'P2 reset selection or module token method is missing.'
}
function Check($condition, $message) {
    if (-not $condition) { throw $message }
}

Check ($select.Invoke($null, @('CEM-P2', '')) -eq 'CEM-P2') `
    'Neutral Identify failed Auto P2 selection.'
Check ($select.Invoke($null, @('CEM-P2', 'CEM-L')) -eq 'CEM-L') `
    'Force CEM-L did not override neutral Identify.'
Check ($select.Invoke($null, @('CEM-P2', 'CEM-H')) -eq 'CEM-H') `
    'Force CEM-H did not override neutral Identify.'
Check ($select.Invoke($null, @('CEM-H', '')) -eq 'CEM-H') `
    'Existing explicit Identify result was lost.'
$invalidRejected = $false
try { $select.Invoke($null, @('UNKNOWN', '')) | Out-Null }
catch { $invalidRejected = $true }
Check $invalidRejected 'Unknown firmware classification was accepted.'
$tokenA = [string]$newToken.Invoke($null, @())
$tokenB = [string]$newToken.Invoke($null, @())
Check ($tokenA -cmatch '^P2-[0-9A-F]{14}$' -and
    $tokenB -cmatch '^P2-[0-9A-F]{14}$' -and
    $tokenA -cne $tokenB) 'New P2 sessions reused or malformed a module token.'
Write-Output 'P2 reset selection and fresh token checks passed.'
