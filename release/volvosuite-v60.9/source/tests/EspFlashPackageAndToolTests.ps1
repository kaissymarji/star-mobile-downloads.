$ErrorActionPreference = 'Stop'
$flash = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\EspFlash.ps1')).Path
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    $flash, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw 'EspFlash.ps1 parse failed' }

foreach ($name in @('Resolve-FirmwareDirectory', 'New-PythonCandidate',
                     'Test-PythonCommand', 'Resolve-EsptoolPython')) {
    $definition = $ast.Find({ param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq $name
    }, $true)
    if (-not $definition) { throw "Missing flash tool function: $name" }
    Invoke-Expression $definition.Extent.Text
}

$expected = (Resolve-Path -LiteralPath (Join-Path $root 'DIY')).Path
if ((Resolve-FirmwareDirectory $root) -cne $expected -or
    (Resolve-FirmwareDirectory $expected) -cne $expected) {
    throw 'Explicit firmware root did not select the verified DIY package'
}
$badRoot = Join-Path $root 'missing-firmware-test-root'
$rejected = $false
try { Resolve-FirmwareDirectory $badRoot | Out-Null }
catch { $rejected = $true }
if (-not $rejected) { throw 'Missing explicit firmware root was accepted' }

$python = @(Get-Command -Name 'python' -CommandType Application -ErrorAction SilentlyContinue) |
    Select-Object -First 1
if ($python) {
    $candidate = New-PythonCandidate $python.Source
    if (-not (Test-PythonCommand -Candidate $candidate -Arguments @(
        '-c', 'import sys; assert sys.version_info >= (3, 10)'))) {
        throw 'Available Python did not pass the interpreter probe'
    }
    if (Test-PythonCommand -Candidate $candidate -Arguments @(
        '-m', 'volvosuite_intentionally_missing_module_for_flash_test')) {
        throw 'Missing Python module was accepted by the flasher probe'
    }
}

$preparedPython = Join-Path ([IO.Path]::Combine($env:LOCALAPPDATA,
    'VolvoSuite', 'flash-python', 'esptool-5.7.0')) 'Scripts\python.exe'
if (Test-Path -LiteralPath $preparedPython -PathType Leaf) {
    $PythonExe = $preparedPython
    $resolvedTool = Resolve-EsptoolPython
    if (@($resolvedTool).Count -ne 1 -or
        $resolvedTool.Exe -cne $preparedPython) {
        throw 'Prepared esptool resolver returned an invalid command object'
    }
}

$text = [IO.File]::ReadAllText($flash).Replace("`r`n", "`n")
$tool = $text.LastIndexOf('$script:FlasherPython = Resolve-EsptoolPython')
$dryRun = $text.LastIndexOf('if ($PrepareToolOnly)')
$idle = $text.LastIndexOf("`nAssert-EspIdle`n")
if ($tool -lt 0 -or $dryRun -lt $tool -or $idle -lt $dryRun) {
    throw 'esptool preparation or dry run occurs after the COM idle probe'
}
Write-Output 'ESP flash package and tool preflight passed without opening COM.'
