param([string]$OutputPath)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'The .NET Framework x86 compiler is missing.' }
$source = Join-Path $PSScriptRoot 'VolvoSuite.cs'
$vehicleCatalog = Join-Path $PSScriptRoot 'VehicleCatalog.cs'
$serviceCenter = Join-Path $PSScriptRoot 'CemServiceCenterDialog.cs'
$access = Join-Path $PSScriptRoot 'SuiteAccess.cs'
$flashDialog = Join-Path $PSScriptRoot 'EspFlashDialog.cs'
$flashScript = Join-Path $PSScriptRoot 'EspFlash.ps1'
if (-not (Test-Path -LiteralPath $flashScript -PathType Leaf)) {
    throw 'The ESP flasher script is missing from the build source.'
}
$flashScriptResource = '/resource:' + $flashScript + ',VolvoSuite.EspFlash.ps1'
$monitorDialog = Join-Path $PSScriptRoot 'EspMonitorDialog.cs'
$v200Dialog = Join-Path $PSScriptRoot 'V200P2Dialog.cs'
$tumbler = Join-Path $PSScriptRoot 'PinTumblerControl.cs'
$timing = Join-Path $PSScriptRoot 'SearchTiming.cs'
$p1Dump = Join-Path $PSScriptRoot 'P1UsbDumpReceiver.cs'
$memoryReadUi = Join-Path $PSScriptRoot 'MemoryReadUi.cs'
$history = Join-Path $PSScriptRoot 'ModuleHistory.cs'
$sessionPaths = Join-Path $PSScriptRoot 'ModuleSessionPaths.cs'
$p2Archive = Join-Path $PSScriptRoot 'P2CheckpointArchive.cs'
$p2ByteOrder = Join-Path $PSScriptRoot 'P2ByteOrder.cs'
$p1Archive = Join-Path $PSScriptRoot 'P1CheckpointArchive.cs'
$p1BranchPlan = Join-Path $PSScriptRoot 'P1BranchPlan.cs'
$p1BranchProtocol = Join-Path $PSScriptRoot 'P1BranchProtocol.cs'
$confirmation = Join-Path $PSScriptRoot 'FirmwareConfirmation.cs'
$depthConfirmation = Join-Path $PSScriptRoot 'P1DepthConfirmation.cs'
$reconnectWatch = Join-Path $PSScriptRoot 'P1ReconnectWatch.cs'
$rankArchiver = Join-Path $PSScriptRoot 'P1DepthRankArchiver.cs'
$output = if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    Join-Path $PSScriptRoot 'VolvoSuite.exe'
} else {
    [IO.Path]::GetFullPath($OutputPath)
}
& $compiler /nologo /warn:4 /warnaserror+ /optimize+ /target:winexe /platform:x86 /main:VolvoSuiteProgram "/out:$output" $flashScriptResource /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll /r:System.Security.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll $source $vehicleCatalog $serviceCenter $access $flashDialog $monitorDialog $v200Dialog $tumbler $timing $p1Dump $memoryReadUi $history $sessionPaths $p2Archive $p2ByteOrder $p1Archive $p1BranchPlan $p1BranchProtocol $confirmation $depthConfirmation $reconnectWatch $rankArchiver
if ($LASTEXITCODE -ne 0) { throw "Volvo Suite build failed: $LASTEXITCODE" }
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
