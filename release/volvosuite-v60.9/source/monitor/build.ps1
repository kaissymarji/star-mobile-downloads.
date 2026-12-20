param([string]$OutputPath)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'The .NET Framework C# compiler is missing.' }
$source = Join-Path $PSScriptRoot 'Program.cs'
$tumbler = Join-Path $PSScriptRoot 'PinTumblerControl.cs'
$timing = Join-Path $PSScriptRoot 'SearchTiming.cs'
$p1 = Join-Path $PSScriptRoot 'P1Monitor.cs'
$p1Dump = Join-Path $PSScriptRoot '..\P1UsbDumpReceiver.cs'
$memoryReadUi = Join-Path $PSScriptRoot '..\MemoryReadUi.cs'
$history = Join-Path $PSScriptRoot '..\ModuleHistory.cs'
$sessionPaths = Join-Path $PSScriptRoot '..\ModuleSessionPaths.cs'
$p2Archive = Join-Path $PSScriptRoot '..\P2CheckpointArchive.cs'
$p2ByteOrder = Join-Path $PSScriptRoot '..\P2ByteOrder.cs'
$p1Archive = Join-Path $PSScriptRoot '..\P1CheckpointArchive.cs'
$branchPlan = Join-Path $PSScriptRoot '..\P1BranchPlan.cs'
$branchProtocol = Join-Path $PSScriptRoot '..\P1BranchProtocol.cs'
$confirmation = Join-Path $PSScriptRoot '..\FirmwareConfirmation.cs'
$depthConfirmation = Join-Path $PSScriptRoot '..\P1DepthConfirmation.cs'
$rankArchiver = Join-Path $PSScriptRoot '..\P1DepthRankArchiver.cs'
$output = if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    Join-Path $PSScriptRoot 'VolvoP2P3Monitor.exe'
} else {
    [IO.Path]::GetFullPath($OutputPath)
}
& $compiler /nologo /warn:4 /warnaserror+ /optimize+ /target:winexe /platform:x86 "/out:$output" /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll /r:System.Security.dll $source $tumbler $timing $p1 $p1Dump $memoryReadUi $history $sessionPaths $p2Archive $p2ByteOrder $p1Archive $branchPlan $branchProtocol $confirmation $depthConfirmation $rankArchiver
if ($LASTEXITCODE -ne 0) { throw "C# compiler failed with exit code $LASTEXITCODE" }
if ($env:VOLVOSUITE_SIGN_ARGS -or $env:VOLVOSUITE_PFX_PATH -or $env:VOLVOSUITE_CERT_THUMBPRINT) {
    $signTool = Get-Command 'signtool.exe' -ErrorAction Stop
    $tsUrl = if ($env:VOLVOSUITE_TIMESTAMP_URL) { $env:VOLVOSUITE_TIMESTAMP_URL } else { 'http://timestamp.digicert.com' }
    $signArgs = 'sign /fd SHA256 /td SHA256 /tr "' + $tsUrl + '"'
    if ($env:VOLVOSUITE_CERT_THUMBPRINT) {
        $signArgs += ' /sha1 "' + $env:VOLVOSUITE_CERT_THUMBPRINT + '"'
    } elseif ($env:VOLVOSUITE_PFX_PATH) {
        $pfx = (Resolve-Path -LiteralPath $env:VOLVOSUITE_PFX_PATH -ErrorAction Stop).Path
        $signArgs += ' /f "' + $pfx + '"'
    }
    if ($env:VOLVOSUITE_SIGN_ARGS) { $signArgs += ' ' + $env:VOLVOSUITE_SIGN_ARGS }
    $signArgs += ' "' + $output + '"'
    $signed = Start-Process -FilePath $signTool.Source -ArgumentList $signArgs -Wait -PassThru -WindowStyle Hidden
    if ($signed.ExitCode -ne 0) { throw "Authenticode signing failed: $($signed.ExitCode)" }
    & $signTool.Source verify /pa $output
    if ($LASTEXITCODE -ne 0) { throw "Authenticode signature verification failed: $LASTEXITCODE" }
}
Write-Output $output
