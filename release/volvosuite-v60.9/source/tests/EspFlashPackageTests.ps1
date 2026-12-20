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
$packageRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$exe = Join-Path $packageRoot 'VolvoSuite.exe'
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
$expected = Join-Path $packageRoot 'source\EspFlash.ps1'
if ((Get-FileHash -LiteralPath $script -Algorithm SHA256).Hash -ne
    (Get-FileHash -LiteralPath $expected -Algorithm SHA256).Hash) {
    throw 'The embedded script differs from the build input.'
}
Remove-Item -LiteralPath $script -Force
Remove-Item -LiteralPath (Split-Path -Parent $script) -Force
Write-Output 'ESP flash package lookup and embedded script tests passed.'
