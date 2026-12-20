$ErrorActionPreference = 'Stop'
$flash = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\EspFlash.ps1')).Path
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    $flash, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw "EspFlash.ps1 parse failed" }
$policy = $ast.Find({ param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
    $node.Name -eq 'Test-IdleP1DepthInitFault'
}, $true)
if (-not $policy) { throw 'P1 idle repair policy is missing' }
Invoke-Expression $policy.Extent.Text

$good = @{
    platform = 'p1'
    error = 'p1_depth_checkpoint_record_invalid'
    state = 'error'
    search = 'idle'
    depthSearchState = 'error'
    canReady = $false
    rmtReady = $false
    programmingMode = $false
    dumpKind = ''
    dumpTotal = 0
}
function Copy-Status([hashtable]$Values) {
    return [pscustomobject]($Values.Clone())
}
if (-not (Test-IdleP1DepthInitFault (Copy-Status $good) 'status')) {
    throw 'Known terminal P1 checkpoint fault was rejected while fully idle'
}
if (-not (Test-IdleP1DepthInitFault (Copy-Status $good) 'p1status')) {
    throw 'P1 status did not agree with generic status'
}
foreach ($change in @(
    @{ key='platform'; value='p2' },
    @{ key='error'; value='p1_transport_release_failed' },
    @{ key='state'; value='running' },
    @{ key='search'; value='running' },
    @{ key='depthSearchState'; value='ranking' },
    @{ key='canReady'; value=$true },
    @{ key='rmtReady'; value=$true },
    @{ key='programmingMode'; value=$true },
    @{ key='dumpKind'; value='eeprom' },
    @{ key='dumpTotal'; value=4096 }
)) {
    $bad = $good.Clone()
    $bad[$change.key] = $change.value
    if (Test-IdleP1DepthInitFault (Copy-Status $bad) 'status') {
        throw "Unsafe repair status was accepted: $($change.key)"
    }
}
foreach ($key in @('canReady','rmtReady','programmingMode','dumpKind','dumpTotal')) {
    $bad = $good.Clone()
    $bad.Remove($key)
    if (Test-IdleP1DepthInitFault (Copy-Status $bad) 'status') {
        throw "Incomplete repair status was accepted: $key"
    }
}
if (Test-IdleP1DepthInitFault (Copy-Status $good) 'p1depthstart') {
    throw 'A non-status reply was accepted'
}
Write-Output 'ESP flash idle P1 repair guard passed.'
