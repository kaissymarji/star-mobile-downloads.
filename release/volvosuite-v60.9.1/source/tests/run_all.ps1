$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) {
    throw 'The .NET Framework C# compiler is missing.'
}
$sourceRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$sources = @(Get-ChildItem -LiteralPath $sourceRoot -Filter '*.cs' -File |
    Sort-Object Name | ForEach-Object FullName)
$tests = @(Get-ChildItem -LiteralPath $PSScriptRoot -Filter '*Tests.cs' -File |
    Sort-Object Name)
$outDir = Join-Path $PSScriptRoot 'test_outputs'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$references = @(
    '/r:System.dll', '/r:System.Core.dll', '/r:System.Drawing.dll',
    '/r:System.Windows.Forms.dll', '/r:System.Web.Extensions.dll',
    '/r:System.Security.dll', '/r:System.IO.Compression.dll',
    '/r:System.IO.Compression.FileSystem.dll'
)
foreach ($test in $tests) {
    $class = [IO.Path]::GetFileNameWithoutExtension($test.Name)
    $exe = Join-Path $outDir ($class + '.exe')
    & $compiler /nologo /warn:4 /warnaserror+ /target:exe "/main:$class" "/out:$exe" @references @sources $test.FullName
    if ($LASTEXITCODE -ne 0) { throw "$class compile failed" }
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "$class failed" }
}
Write-Output "Passed $($tests.Count) Windows host test programs with /warnaserror+."
